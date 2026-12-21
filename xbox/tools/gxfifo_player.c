// SPDX-License-Identifier: MIT
// The player of a console's GX recording (gxfifo_player.h). The registers' layouts as wl/platform/gx_record.c and
// gx_rules.c read them (libogc's gx.c writes them; Dolphin's BPMemory, CPMemory and XFMemory name them); the
// transform unit's arithmetic as the RVL SDK's GX.pdf states it (5.1 p34 the position and normal matrices, 6.3 p44
// the lighting equation, 7 the coordinate generators and their post-transform matrices) and Dolphin's software
// transform computes it.
#include "xbox/tools/gxfifo_player.h"

#include "xbox/tools/gxfifo_tmem.h"
#include "xbox/tools/gxfifo_vcache.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_record.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_renderer_host.h"
#include "wl/platform/host/tev_host.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"

#define MEM1_BYTES 0x01800000u
#define MEM2_BASE 0x10000000u
#define MEM2_BYTES 0x04000000u
#define TMEM_HIGH 0x80000u // TMEM's high bank, where TLUTs are loaded (offset x 512 from its start)
#define TLUT_LINES (TMEM_HIGH / 32u) // its 32-byte lines: a TLUT entry fills one (GX.pdf 8.6.3)
#define BANDS_MAX 64u

static const char *const k_approx_names[WL_GXF_APPROXS] = {
    "fog", "indirect", "logic_op", "dither", "alpha_two", "tev_register", "tev_prev", "ras_channel",
    "depth_range", "scissor_offset", "texgen_kind", "specular", "tex_format", "tex_memory", "tex_size",
    "copy_format", "copy_half", "clear_split", "ztex", "ztex_restore", "line_width", "tex_lod_clamp",
    "tlut_memory", "tlut_other", "tlut_none", "su_scale",
};

const char *wl_gxf_approx_name(unsigned k) {
    return k < WL_GXF_APPROXS ? k_approx_names[k] : "?";
}

typedef struct {
    float pos[3], nrm[3][3];
    bool has_nrm;
    uint8_t color[2][4];
    float tex[8][2];
    uint8_t pos_idx, tex_idx[8];
} Vtx;

typedef struct {
    WlGxRegs regs;
    WlGxParser parser;
    uint8_t *mem1, *mem2;
    // TMEM's high bank as TLUT loads leave it: GX writes each 16-bit entry 16 times, a 32-byte line an entry, and a
    // lookup ORs the texel's index (times 32 bytes) into the slot's address (GX.pdf 8.6.3; gx_shadow.h's
    // wl_gx_shadow_tlut_tmem): an entry a line, and where each line's entry came from (TLUT_FROM_*)
    uint16_t *tlut_line;
    uint8_t *tlut_from;
    uint8_t tlut_buf[8][512]; // each map's TLUT as gxsoft reads it (big-endian entries), made at its draw
    WlGxfResult *out;
    const WlGxfOptions *opt;
    const WlHostGxRenderer *ren;
    uint32_t bands, band_rows, band_addr[BANDS_MAX];
    struct {
        bool done;
        uint32_t w, rows;
    } band[BANDS_MAX];
    uint32_t draw_index;
    bool stopped, efb_alpha;
    WlGxDirectVertex *verts;
    uint32_t verts_cap;
    WlHostGxDirect st;
    WlGxfTmem *tmem;     // the texture cache's model (WlGxfOptions.tmem; NULL: off)
    bool draw_stale;     // the draw being made read a stale line
    WlGxfVcache *vcache; // GX's vertex cache's model (WlGxfOptions.vcache; NULL: off)
} Player;

static Player *g_p; // (gxsoft's draw hook has its own user; the player is one at a time as gxsoft is)

static float fbits(uint32_t v) {
    float f;
    memcpy(&f, &v, sizeof f);
    return f;
}

static uint8_t *mem_at(Player *p, uint32_t address, uint32_t bytes) {
    if (address < MEM1_BYTES && bytes <= MEM1_BYTES - address) {
        return p->mem1 + address;
    }
    if (address >= MEM2_BASE && address - MEM2_BASE < MEM2_BYTES && bytes <= MEM2_BYTES - (address - MEM2_BASE)) {
        return p->mem2 + (address - MEM2_BASE);
    }
    return NULL;
}

static bool on_read(void *user, uint32_t address, void *dst, uint32_t bytes) {
    uint8_t *m = mem_at(user, address, bytes);

    if (m == NULL) {
        return false;
    }
    memcpy(dst, m, bytes);
    return true;
}

// (the vertex cache's model: a 32-byte line of the player's memory)
static const uint8_t *line_at(void *user, uint32_t address) {
    return mem_at(user, address, 32u);
}

// the parser's commands: the vertex cache invalidated (0x48)
static void on_command(void *user, uint8_t opcode, uint32_t a, uint32_t b) {
    Player *p = user;

    (void)a;
    (void)b;
    if (opcode == 0x48u) {
        p->out->vc_invalidates++;
        if (p->vcache != NULL) {
            wl_gxf_vcache_invalidate(p->vcache);
        }
        if (p->opt != NULL && p->opt->vcache_invalidate != NULL) {
            p->opt->vcache_invalidate(p->opt->user, p->draw_index);
        }
    }
}

// the parser's indexed reads: an indexed XF load's (arrays 12-15), through the vertex cache (GX.pdf E.3.2.3 p185)
static void on_indexed(void *user, unsigned array, uint32_t lo, uint32_t hi, uint32_t element) {
    Player *p = user;
    uint32_t address;
    const uint8_t *m;

    (void)hi;
    if (array < 12u) {
        return;
    }
    p->out->xf_indexed_loads++;
    address = (p->regs.cp[0xA0u + array] & 0x3FFFFFFFu) + lo * (p->regs.cp[0xB0u + array] & 0xFFFu);
    m = mem_at(p, address, element);
    if (p->vcache != NULL && m != NULL) {
        uint32_t stale = 0, bound = 0;

        (void)wl_gxf_vcache_read(p->vcache, p->draw_index, address, element, m, line_at, p, true, &stale, &bound);
        if ((stale != 0u || bound != 0u) && p->opt->vcache_stale != NULL) {
            p->opt->vcache_stale(p->opt->user, p->draw_index, array, lo, address, element, stale, bound);
        }
    }
}

static void approx(Player *p, WlGxfApprox k) {
    p->out->approx[k]++;
}

enum {
    TLUT_FROM_NONE,   // no load wrote the line
    TLUT_FROM_LOAD,   // a load of the frame's, or a 'T' record of the bytes as the load read them
    TLUT_FROM_MEMORY, // a 'T' record of the load's memory at the frame's start (an older recorder's)
    TLUT_FROM_OTHER   // another recording's 'T' record (WlGxfOptions.tluts)
};

// a TLUT load's `bytes` (big-endian entries) into TMEM at `off` (bytes from the high bank's start: 512 x the load's
// offset), an entry a line
static void tlut_write(Player *p, uint32_t off, const uint8_t *entries, uint32_t bytes, uint8_t from) {
    uint32_t line = off / 32u, k;

    for (k = 0; k + 2u <= bytes; k += 2u) {
        uint32_t at = (line + k / 2u) % TLUT_LINES;

        p->tlut_line[at] = (uint16_t)(entries[k] << 8 | entries[k + 1u]);
        p->tlut_from[at] = from;
    }
}

// a 'T' record (u32 offset, its bit 31 WL_GX_RECORD_TLUT_LOADED, then the bytes) into TMEM
static void tlut_record(Player *p, const uint8_t *b, uint32_t n, bool other) {
    uint32_t word;

    if (n < 4u) {
        return;
    }
    word = wl_rd_le32(b);
    tlut_write(p, (word & 0x3FFu) * 512u, b + 4, n - 4u,
               other ? TLUT_FROM_OTHER : (word & WL_GX_RECORD_TLUT_LOADED) ? TLUT_FROM_LOAD : TLUT_FROM_MEMORY);
}

// ---- pixel engine and TEV state from BP ---------------------------------------------------------------------------

static uint32_t clear_rgba(const WlGxRegs *r) {
    uint32_t ar = r->bp[0x4F], gb = r->bp[0x50];
    return (ar & 0xFFu) << 24 | ((gb >> 8) & 0xFFu) << 16 | (gb & 0xFFu) << 8 | ((ar >> 8) & 0xFFu);
}

static int clamp8(int v, Player *p, bool *noted) {
    if (v < 0 || v > 255) {
        if (!*noted) {
            approx(p, WL_GXF_APPROX_TEV_REGISTER);
            *noted = true;
        }
        return v < 0 ? 0 : 255;
    }
    return v;
}

// a colour register's four 11-bit signed channels (RA at 0xE0 + 2n, BG at 0xE1 + 2n)
static void tev_color(const uint32_t *set, unsigned n, int c[4]) {
    uint32_t ra = set[2u * n], bg = set[2u * n + 1u];
    int r = (int)(ra & 0x7FFu), a = (int)((ra >> 12) & 0x7FFu), b = (int)(bg & 0x7FFu), g = (int)((bg >> 12) & 0x7FFu);

    c[0] = r >= 1024 ? r - 2048 : r;
    c[1] = g >= 1024 ? g - 2048 : g;
    c[2] = b >= 1024 ? b - 2048 : b;
    c[3] = a >= 1024 ? a - 2048 : a;
}

static void tev_program(Player *p, WlTevProgram *t) {
    const WlGxRegs *r = &p->regs;
    uint32_t genmode = r->bp[0], stages = ((genmode >> 10) & 15u) + 1u, s, k;
    bool noted = false;

    wl_tev_program_init(t);
    t->stage_count = (uint8_t)stages;
    for (s = 0; s < stages; s++) {
        WlTevStage *st = &t->stages[s];
        uint32_t tref = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u), ce = r->bp[0xC0u + 2u * s],
                 ae = r->bp[0xC1u + 2u * s], ksel = r->bp[0xF6u + s / 2u] >> ((s & 1u) ? 14u : 4u);
        uint32_t chan = (tref >> 7) & 7u;
        unsigned half;

        if ((tref >> 6) & 1u) {
            st->texmap = (uint8_t)(tref & 7u);
            st->texcoord = (uint8_t)((tref >> 3) & 7u);
        } else {
            st->texmap = st->texcoord = WL_TEV_NONE;
        }
        // (the hardware's channel ids: 0 COLOR0A0, 1 COLOR1A1, 5 and 6 the bump alphas, 7 zero)
        if (chan == 0u || chan == 1u) {
            st->channel = (uint8_t)(WL_TEV_CH_COLOR0A0 + chan);
        } else {
            st->channel = WL_TEV_CH_ZERO;
            if (chan == 5u || chan == 6u) {
                approx(p, WL_GXF_APPROX_RAS_CHANNEL);
            }
        }
        st->ras_swap = (uint8_t)(ae & 3u);
        st->tex_swap = (uint8_t)((ae >> 2) & 3u);
        st->kcsel = (uint8_t)(ksel & 31u);
        st->kasel = (uint8_t)((ksel >> 5) & 31u);
        for (half = 0; half < 2u; half++) {
            WlTevHalf *h = half == 0u ? &st->color : &st->alpha;
            uint32_t e = half == 0u ? ce : ae, bias = (e >> 16) & 3u, sub = (e >> 18) & 1u, scale = (e >> 20) & 3u;

            if (half == 0u) {
                h->in[3] = (uint8_t)(e & 15u);
                h->in[2] = (uint8_t)((e >> 4) & 15u);
                h->in[1] = (uint8_t)((e >> 8) & 15u);
                h->in[0] = (uint8_t)((e >> 12) & 15u);
            } else {
                h->in[3] = (uint8_t)((e >> 4) & 7u);
                h->in[2] = (uint8_t)((e >> 7) & 7u);
                h->in[1] = (uint8_t)((e >> 10) & 7u);
                h->in[0] = (uint8_t)((e >> 13) & 7u);
            }
            if (bias == 3u) {
                // (a compare: the scale's bits choose R8, GR16, BGR24 or RGB8, the op's bit GT or EQ)
                h->op = (uint8_t)(WL_TEV_COMP_R8_GT + scale * 2u + sub);
                h->bias = WL_TEV_BIAS_ZERO;
                h->scale = WL_TEV_SCALE_1;
            } else {
                h->op = (uint8_t)(sub ? WL_TEV_SUB : WL_TEV_ADD);
                h->bias = (uint8_t)bias;
                h->scale = (uint8_t)scale;
            }
            h->clamp = (uint8_t)((e >> 19) & 1u);
            h->dest = (uint8_t)((e >> 22) & 3u);
        }
    }
    // the swap tables: KSEL 2t's bits 0-1 and 2-3 the red and green sources, 2t + 1's the blue and alpha
    for (k = 0; k < 4u; k++) {
        uint32_t a = r->bp[0xF6u + 2u * k], b = r->bp[0xF7u + 2u * k];
        wl_tev_set_swap(t, k, (uint8_t)(a & 3u), (uint8_t)((a >> 2) & 3u), (uint8_t)(b & 3u), (uint8_t)((b >> 2) & 3u));
    }
    for (k = 0; k < 4u; k++) {
        int c[4];

        tev_color(r->tev_konst, k, c);
        t->konst[k] = (uint32_t)(c[0] & 0xFF) << 24 | (uint32_t)(c[1] & 0xFF) << 16 | (uint32_t)(c[2] & 0xFF) << 8 |
                      (uint32_t)(c[3] & 0xFF);
        t->konst_external |= (uint8_t)(1u << k);
        tev_color(r->tev_reg, k, c);
        if (k == 0u) {
            if (c[0] | c[1] | c[2] | c[3]) {
                approx(p, WL_GXF_APPROX_TEV_PREV);
            }
            continue;
        }
        t->preload[k] = (uint32_t)clamp8(c[0], p, &noted) << 24 | (uint32_t)clamp8(c[1], p, &noted) << 16 |
                        (uint32_t)clamp8(c[2], p, &noted) << 8 | (uint32_t)clamp8(c[3], p, &noted);
        t->preload_mask |= (uint8_t)(1u << k);
    }
}

static const uint8_t k_min_filter[8] = {
    // (the hardware's minification codes to WlGxFilter: 0 near, 4 linear, 1/5 mip nearest, 2/6 mip linear)
    WL_GX_FILTER_NEAREST, WL_GX_FILTER_NEAREST_MIP_NEAREST, WL_GX_FILTER_NEAREST_MIP_LINEAR, WL_GX_FILTER_NEAREST,
    WL_GX_FILTER_LINEAR, WL_GX_FILTER_LINEAR_MIP_NEAREST, WL_GX_FILTER_LINEAR_MIP_LINEAR, WL_GX_FILTER_LINEAR};

static unsigned map_reg(unsigned map, unsigned k) {
    return (map < 4u ? 0x80u : 0xA0u) + 4u * k + (map & 3u);
}

// map m's texture object from its registers (false: left empty)
static bool texture(Player *p, unsigned m, WlGxTexObj *tex, WlGxTlut *tlut, bool *has_tlut) {
    const WlGxRegs *r = &p->regs;
    uint32_t mode0 = r->bp[map_reg(m, 0)], mode1 = r->bp[map_reg(m, 1)], image0 = r->bp[map_reg(m, 2)];
    uint32_t w = (image0 & 0x3FFu) + 1u, h = ((image0 >> 10) & 0x3FFu) + 1u, gxf = (image0 >> 20) & 15u;
    uint32_t address = 0, bytes = wl_gx_regs_texture_bytes(r, m, &address), levels = 1, l, sum = 0;
    uint8_t format;
    WlGxTexDesc d;
    const uint8_t *image;

    *has_tlut = false;
    switch (gxf) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: format = (uint8_t)gxf; break;
    case 8: format = WL_GX_TEX_C4; break;
    case 9: format = WL_GX_TEX_C8; break;
    case 14: format = WL_GX_TEX_CMPR; break;
    default: approx(p, WL_GXF_APPROX_TEX_FORMAT); return false;
    }
    image = bytes != 0u ? mem_at(p, address, bytes) : NULL;
    if (image == NULL) {
        approx(p, WL_GXF_APPROX_TEX_MEMORY);
        return false;
    }
    if (p->tmem != NULL) {
        uint32_t stale = 0, rewritten = 0;

        image = wl_gxf_tmem_read(p->tmem, r, m, p->draw_index, address, bytes, image, &stale, &rewritten);
        p->draw_stale |= stale != 0u;
        if ((stale != 0u || rewritten != 0u) && p->opt->stale != NULL) {
            p->opt->stale(p->opt->user, p->draw_index, m, address, stale, rewritten, (bytes + 31u) / 32u);
        }
    }
    for (l = 0; sum < bytes; l++) {
        uint32_t lw = w >> l, lh = h >> l;
        sum += wl_gx_tex_level_bytes(gxf, lw ? lw : 1u, lh ? lh : 1u);
    }
    levels = l;
    if ((mode0 >> 21) & 1u || (mode0 >> 8) & 1u || ((mode0 >> 19) & 3u) != 0u || (mode1 & 0xFFu) != 0u) {
        approx(p, WL_GXF_APPROX_TEX_LOD_CLAMP);
    }
    memset(&d, 0, sizeof d);
    d.image = image;
    d.width = (uint16_t)w;
    d.height = (uint16_t)h;
    d.format = format;
    d.mips = (uint8_t)levels;
    d.sampler.wrap_s = (uint8_t)(mode0 & 3u);
    d.sampler.wrap_t = (uint8_t)((mode0 >> 2) & 3u);
    d.sampler.mag_filter = (uint8_t)((mode0 >> 4) & 1u);
    d.sampler.min_filter = k_min_filter[(mode0 >> 5) & 7u];
    d.sampler.pinned = true;
    d.sampler.lod_bias = (float)(int8_t)((mode0 >> 9) & 0xFFu) / 32.0f;
    if (wl_gx_tex_init_ex(tex, &d) != WL_OK) {
        return false;
    }
    if (format == WL_GX_TEX_C4 || format == WL_GX_TEX_C8) {
        uint32_t t = r->bp[map_reg(m, 6)], line = (t & 0x3FFu) * 512u / 32u;
        uint32_t entries = format == WL_GX_TEX_C4 ? 16u : 256u, i;
        unsigned from = 0;

        // (entry i at the slot's address ORed with i lines)
        for (i = 0; i < entries; i++) {
            uint32_t at = (line | i) % TLUT_LINES;

            p->tlut_buf[m][2u * i] = (uint8_t)(p->tlut_line[at] >> 8);
            p->tlut_buf[m][2u * i + 1u] = (uint8_t)p->tlut_line[at];
            from |= 1u << p->tlut_from[at];
        }
        if (from & (1u << TLUT_FROM_OTHER)) {
            approx(p, WL_GXF_APPROX_TLUT_OTHER);
        } else if (from & (1u << TLUT_FROM_MEMORY)) {
            approx(p, WL_GXF_APPROX_TLUT_MEMORY);
        } else if (from == 1u << TLUT_FROM_NONE) {
            approx(p, WL_GXF_APPROX_TLUT_NONE);
        }
        if (wl_gx_tlut_init(tlut, p->tlut_buf[m], (WlGxTlutFormat)((t >> 10) & 3u), (uint16_t)entries) != WL_OK) {
            return true; // (gxsoft's issue "no TLUT")
        }
        *has_tlut = true;
    }
    return true;
}

static void pixel_state(Player *p, WlHostGxDirect *st) {
    const WlGxRegs *r = &p->regs;
    uint32_t z = r->bp[0x40], b = r->bp[0x41], ac = r->bp[0xF3], pe = r->bp[0x43];
    uint32_t c0 = (ac >> 16) & 7u, c1 = (ac >> 19) & 7u, logic = (ac >> 22) & 3u;
    static const uint8_t cull[4] = {WL_GX_CULL_NONE, WL_GX_CULL_BACK, WL_GX_CULL_FRONT, WL_GX_CULL_ALL};

    st->z_test = z & 1u;
    st->z_func = (WlGxCompare)((z >> 1) & 7u);
    st->z_write = (z >> 4) & 1u;
    st->z_early = (pe >> 6) & 1u;
    st->color_update = (b >> 3) & 1u;
    st->alpha_update = (b >> 4) & 1u;
    st->blend_destination = (WlGxBlendFactor)((b >> 5) & 7u);
    st->blend_source = (WlGxBlendFactor)((b >> 8) & 7u);
    // (blending, else subtract, else the logic op of bits 12-15 when bit 1 says: gxsoft's BM_LOGIC, GX_LO_* being the
    // hardware's codes)
    st->blend_mode = (b >> 11) & 1u    ? WL_GX_BM_SUBTRACT
                     : (b & 1u)        ? WL_GX_BM_BLEND
                     : (b >> 1) & 1u   ? WL_GX_BM_LOGIC
                                       : WL_GX_BM_NONE;
    st->logic_op = (WlGxLogicOp)((b >> 12) & 15u);
    // (the dither, bit 2: gxsoft dithers an RGBA6 EFB's writes as GX.pdf 11.4 eq. 11-7, the console's cases exactly)
    st->dither_off = !((b >> 2) & 1u);
    // (GXSetDstAlpha: BP 0x42, bit 8 on, the alpha in bits 0-7)
    st->dst_alpha_on = (r->bp[0x42] >> 8) & 1u;
    st->dst_alpha = (uint8_t)r->bp[0x42];
    // (the alpha compare: two tests joined by AND, OR, XOR or XNOR, as gxsoft takes them)
    st->alpha_func = (WlGxCompare)c0;
    st->alpha_ref = (uint8_t)ac;
    st->alpha_two = true;
    st->alpha_op = (WlGxAlphaOp)logic;
    st->alpha_func1 = (WlGxCompare)c1;
    st->alpha_ref1 = (uint8_t)(ac >> 8);
    st->cull = (WlGxCull)cull[(r->bp[0] >> 14) & 3u];
    {
        // (the scissor: top and left in bits 0-10 and 12-22 of 0x20, bottom and right of 0x21, inclusive, 342 on)
        uint32_t tl = r->bp[0x20], br = r->bp[0x21];
        int top = (int)(tl & 0x7FFu) - 342, left = (int)((tl >> 12) & 0x7FFu) - 342;
        int bottom = (int)(br & 0x7FFu) - 342, right = (int)((br >> 12) & 0x7FFu) - 342;

        top = top < 0 ? 0 : top;
        left = left < 0 ? 0 : left;
        st->scissor[0] = (uint32_t)left;
        st->scissor[1] = (uint32_t)top;
        st->scissor[2] = right >= left ? (uint32_t)(right - left + 1) : 0u;
        st->scissor[3] = bottom >= top ? (uint32_t)(bottom - top + 1) : 0u;
        // (the offset: (x + 342) / 2 in bits 0-9, (y + 342) / 2 in 10-19, GX_SetScissorBoxOffset's: 171 is none)
        if ((r->bp[0x59] & 0xFFFFFu) != (171u | 171u << 10) && wl_gx_regs_bp_known(r, 0x59)) {
            approx(p, WL_GXF_APPROX_SCISSOR_OFFSET);
        }
    }
    if (((r->bp[0xF1] >> 21) & 7u) != 0u) {
        approx(p, WL_GXF_APPROX_FOG); // (the fog's select: BP 0xF1, FOG_PARAM3, bits 21-23; 0xF2 is its colour)
    }
    if (((r->bp[0] >> 16) & 7u) != 0u) {
        approx(p, WL_GXF_APPROX_INDIRECT);
    }
}

static void transform_state(Player *p, WlHostGxDirect *st) {
    const uint32_t *x = p->regs.xf;
    float wd = fbits(x[0x101A]), ht = fbits(x[0x101B]), zr = fbits(x[0x101C]), xo = fbits(x[0x101D]),
          yo = fbits(x[0x101E]), zf = fbits(x[0x101F]);

    memset(st->projection, 0, sizeof st->projection);
    st->orthographic = x[0x1026] != 0u;
    st->projection[0][0] = fbits(x[0x1020]);
    st->projection[1][1] = fbits(x[0x1022]);
    st->projection[2][2] = fbits(x[0x1024]);
    st->projection[2][3] = fbits(x[0x1025]);
    if (st->orthographic) {
        st->projection[0][3] = fbits(x[0x1021]);
        st->projection[1][3] = fbits(x[0x1023]);
        st->projection[3][3] = 1.0f;
    } else {
        st->projection[0][2] = fbits(x[0x1021]);
        st->projection[1][2] = fbits(x[0x1023]);
        st->projection[3][2] = -1.0f;
    }
    // (GX_SetViewport: wd = w / 2, ht = -h / 2, origins x + w / 2 + 342 and y + h / 2 + 342, zfar = far x 2^24-1,
    // zrange = (far - near) x 2^24-1)
    st->viewport[0] = xo - 342.0f - wd;
    st->viewport[1] = yo - 342.0f + ht;
    st->viewport[2] = 2.0f * wd;
    st->viewport[3] = -2.0f * ht;
    if (fabsf(zf - 16777215.0f) > 1.0f || fabsf(zr - 16777215.0f) > 1.0f) {
        approx(p, WL_GXF_APPROX_DEPTH_RANGE);
    }
}

// ---- vertices ---------------------------------------------------------------------------------------------------

static float component(const uint8_t *b, uint32_t type, float scale) {
    switch (type & 7u) {
    case 0: return (float)b[0] * scale;
    case 1: return (float)(int8_t)b[0] * scale;
    case 2: return (float)wl_rd_be16(b) * scale;
    case 3: return (float)(int16_t)wl_rd_be16(b) * scale;
    default: return fbits(wl_rd_be32(b));
    }
}

static uint32_t comp_bytes(uint32_t type) {
    static const uint8_t bytes[8] = {1, 1, 2, 2, 4, 4, 4, 4};
    return bytes[type & 7u];
}

static void colour(const uint8_t *b, uint32_t type, uint8_t out[4]) {
    uint32_t v;

    switch (type & 7u) {
    case 0: // RGB565
        v = wl_rd_be16(b);
        out[0] = (uint8_t)((v >> 11) * 255u / 31u);
        out[1] = (uint8_t)(((v >> 5) & 63u) * 255u / 63u);
        out[2] = (uint8_t)((v & 31u) * 255u / 31u);
        out[3] = 255;
        break;
    case 1: // RGB888
    case 2: // RGB888x
        out[0] = b[0], out[1] = b[1], out[2] = b[2], out[3] = 255;
        break;
    case 3: // RGBA4444
        v = wl_rd_be16(b);
        out[0] = (uint8_t)((v >> 12) * 17u), out[1] = (uint8_t)(((v >> 8) & 15u) * 17u);
        out[2] = (uint8_t)(((v >> 4) & 15u) * 17u), out[3] = (uint8_t)((v & 15u) * 17u);
        break;
    case 4: // RGBA6666
        v = (uint32_t)b[0] << 16 | (uint32_t)b[1] << 8 | b[2];
        out[0] = (uint8_t)(((v >> 18) & 63u) * 255u / 63u), out[1] = (uint8_t)(((v >> 12) & 63u) * 255u / 63u);
        out[2] = (uint8_t)(((v >> 6) & 63u) * 255u / 63u), out[3] = (uint8_t)((v & 63u) * 255u / 63u);
        break;
    default: out[0] = b[0], out[1] = b[1], out[2] = b[2], out[3] = b[3]; break;
    }
}

// an attribute's bytes: in the vertex (mode 1) or in its array at the vertex's index (modes 2, 3); NULL when the
// array's element is outside the recorded memory
static const uint8_t *attr(Player *p, const uint8_t **v, uint32_t mode, uint32_t direct, unsigned array,
                           uint32_t element) {
    const uint8_t *b = *v, *m;
    uint32_t index, address;

    if ((mode & 3u) == 1u) {
        *v += direct;
        return b;
    }
    index = (mode & 3u) == 3u ? wl_rd_be16(b) : b[0];
    *v += (mode & 3u) == 3u ? 2u : 1u;
    address = (p->regs.cp[0xA0u + array] & 0x3FFFFFFFu) + index * (p->regs.cp[0xB0u + array] & 0xFFFu);
    m = mem_at(p, address, element);
    if (p->vcache != NULL && m != NULL) {
        uint32_t stale = 0, bound = 0;
        const uint8_t *served = wl_gxf_vcache_read(p->vcache, p->draw_index, address, element, m, line_at, p, false,
                                                   &stale, &bound);

        if ((stale != 0u || bound != 0u) && p->opt->vcache_stale != NULL) {
            p->opt->vcache_stale(p->opt->user, p->draw_index, array, index, address, element, stale, bound);
        }
        m = p->opt->vcache == WL_GXF_VCACHE_MODEL ? served : m;
    }
    return m;
}

static void vertex_read(Player *p, unsigned format, const uint8_t *v, Vtx *o) {
    const WlGxRegs *r = &p->regs;
    uint32_t lo = r->cp[0x50], hi = r->cp[0x60], a = r->cp[0x70 + format], b = r->cp[0x80 + format],
             c = r->cp[0x90 + format], n, k;
    bool dequant = (a >> 30) & 1u;
    const uint8_t *e;
    uint32_t m0 = r->xf[0x1018], m1 = r->xf[0x1019];

    memset(o, 0, sizeof *o);
    o->pos_idx = (uint8_t)(m0 & 63u);
    for (n = 0; n < 8u; n++) {
        o->tex_idx[n] = (uint8_t)(n < 4u ? (m0 >> (6u * (n + 1u))) & 63u : (m1 >> (6u * (n - 4u))) & 63u);
    }
    if (lo & 1u) {
        o->pos_idx = *v++;
    }
    for (n = 0; n < 8u; n++) {
        if ((lo >> (1u + n)) & 1u) {
            o->tex_idx[n] = *v++;
        }
    }
    {
        uint32_t type = (a >> 1) & 7u, cnt = (a & 1u) ? 3u : 2u, cb = comp_bytes(type);
        float scale = (type <= 1u && !dequant) ? 1.0f : 1.0f / (float)(1u << ((a >> 4) & 31u));

        if ((e = attr(p, &v, lo >> 9, cnt * cb, 0, cnt * cb)) != NULL) {
            for (k = 0; k < cnt; k++) {
                o->pos[k] = component(e + k * cb, type, scale);
            }
        }
    }
    if ((lo >> 11) & 3u) {
        uint32_t type = (a >> 10) & 7u, cb = comp_bytes(type);
        bool nbt = (a >> 9) & 1u, three = nbt && ((a >> 31) & 1u);
        float scale = type <= 1u ? 1.0f / 64.0f : type <= 3u ? 1.0f / 16384.0f : 1.0f;
        unsigned vecs = nbt ? 3u : 1u, i;

        o->has_nrm = true;
        if (three && ((lo >> 11) & 3u) >= 2u) {
            for (i = 0; i < 3u; i++) {
                if ((e = attr(p, &v, lo >> 11, 0, 1, 3u * cb)) != NULL) {
                    for (k = 0; k < 3u; k++) {
                        o->nrm[i][k] = component(e + k * cb, type, scale);
                    }
                }
            }
        } else if ((e = attr(p, &v, lo >> 11, vecs * 3u * cb, 1, vecs * 3u * cb)) != NULL) {
            for (i = 0; i < vecs; i++) {
                for (k = 0; k < 3u; k++) {
                    o->nrm[i][k] = component(e + (i * 3u + k) * cb, type, scale);
                }
            }
        }
    }
    for (n = 0; n < 2u; n++) {
        static const uint8_t cb[8] = {2, 3, 4, 2, 3, 4, 4, 4};
        uint32_t type = (a >> (n == 0u ? 14u : 18u)) & 7u;

        if ((lo >> (13u + 2u * n)) & 3u) {
            if ((e = attr(p, &v, lo >> (13u + 2u * n), cb[type], 2u + n, cb[type])) != NULL) {
                colour(e, type, o->color[n]);
            }
        }
    }
    {
        const uint32_t cnt_fmt[8] = {a >> 21, b, b >> 9, b >> 18, b >> 27, c >> 5, c >> 14, c >> 23};
        const uint32_t frac[8] = {(a >> 25) & 31u, (b >> 4) & 31u, (b >> 13) & 31u, (b >> 22) & 31u, c & 31u,
                                  (c >> 9) & 31u, (c >> 18) & 31u, (c >> 27) & 31u};

        for (n = 0; n < 8u; n++) {
            uint32_t type = (cnt_fmt[n] >> 1) & 7u, cnt = (cnt_fmt[n] & 1u) ? 2u : 1u, cbytes = comp_bytes(type);
            float scale = (type <= 1u && !dequant) ? 1.0f : 1.0f / (float)(1u << frac[n]);

            if ((hi >> (2u * n)) & 3u) {
                if ((e = attr(p, &v, hi >> (2u * n), cnt * cbytes, 4u + n, cnt * cbytes)) != NULL) {
                    for (k = 0; k < cnt; k++) {
                        o->tex[n][k] = component(e + k * cbytes, type, scale);
                    }
                }
            }
        }
    }
}

static void mat_apply(const uint32_t *x, uint32_t row_address, unsigned rows, const float in[4], float out[3]) {
    unsigned r, c;

    for (r = 0; r < rows; r++) {
        float s = 0.0f;
        for (c = 0; c < 4u; c++) {
            s += fbits(x[(row_address + r * 4u + c) & 0xFFFu]) * in[c];
        }
        out[r] = s;
    }
}

static float clamp01(float v) {
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

// channel `ch` (0 COLOR0, 1 COLOR1) of a vertex, its colour (alpha = false) or its alpha, lit as XF's control says
static void light(Player *p, unsigned ch, bool alpha, const float view[3], const float nrm[3], const Vtx *vt,
                  float out[4]) {
    const uint32_t *x = p->regs.xf;
    uint32_t ctrl = x[(alpha ? 0x1010u : 0x100Eu) + ch], mat = x[0x100Cu + ch], amb = x[0x100Au + ch];
    uint32_t lights = ((ctrl >> 2) & 15u) | ((ctrl >> 11) & 15u) << 4, dfn = (ctrl >> 7) & 3u, attn = (ctrl >> 9) & 3u;
    float m[4], a[4], lit[4] = {0, 0, 0, 0};
    unsigned k, i;

    for (k = 0; k < 4u; k++) {
        m[k] = (ctrl & 1u) ? vt->color[ch][k] / 255.0f : (float)((mat >> (24u - 8u * k)) & 0xFFu) / 255.0f;
        a[k] = ((ctrl >> 6) & 1u) ? vt->color[ch][k] / 255.0f : (float)((amb >> (24u - 8u * k)) & 0xFFu) / 255.0f;
    }
    if (!((ctrl >> 1) & 1u)) {
        memcpy(out, m, sizeof m);
        return;
    }
    for (i = 0; i < 8u; i++) {
        const uint32_t *l = x + 0x600u + 16u * i;
        float col[4], ldir[3], d2, d, cosa, at = 1.0f, diff;

        if (!((lights >> i) & 1u)) {
            continue;
        }
        for (k = 0; k < 4u; k++) {
            col[k] = (float)((l[3] >> (24u - 8u * k)) & 0xFFu) / 255.0f;
        }
        if (attn == 1u) {
            // (specular: the light's position the half-angle's direction)
            float hx = fbits(l[10]), hy = fbits(l[11]), hz = fbits(l[12]), hl = sqrtf(hx * hx + hy * hy + hz * hz);
            float dn;

            approx(p, WL_GXF_APPROX_SPECULAR);
            ldir[0] = hl > 0 ? hx / hl : 0, ldir[1] = hl > 0 ? hy / hl : 0, ldir[2] = hl > 0 ? hz / hl : 0;
            dn = nrm[0] * ldir[0] + nrm[1] * ldir[1] + nrm[2] * ldir[2];
            cosa = dn >= 0.0f ? nrm[0] * fbits(l[13]) + nrm[1] * fbits(l[14]) + nrm[2] * fbits(l[15]) : 0.0f;
            cosa = cosa > 0.0f ? cosa : 0.0f;
            at = fbits(l[4]) + fbits(l[5]) * cosa + fbits(l[6]) * cosa * cosa;
            at = at > 0.0f ? at : 0.0f;
            d = fbits(l[7]) + fbits(l[8]) * cosa + fbits(l[9]) * cosa * cosa;
            at = d != 0.0f ? at / d : 0.0f;
        } else {
            ldir[0] = fbits(l[10]) - view[0], ldir[1] = fbits(l[11]) - view[1], ldir[2] = fbits(l[12]) - view[2];
            d2 = ldir[0] * ldir[0] + ldir[1] * ldir[1] + ldir[2] * ldir[2];
            d = sqrtf(d2);
            if (d > 0.0f) {
                ldir[0] /= d, ldir[1] /= d, ldir[2] /= d;
            }
            if (attn == 3u) {
                // (spot: the cosine to the light's direction through its polynomial, over the distance's)
                cosa = ldir[0] * fbits(l[13]) + ldir[1] * fbits(l[14]) + ldir[2] * fbits(l[15]);
                cosa = cosa > 0.0f ? cosa : 0.0f;
                at = fbits(l[4]) + fbits(l[5]) * cosa + fbits(l[6]) * cosa * cosa;
                at = at > 0.0f ? at : 0.0f;
                d = fbits(l[7]) + fbits(l[8]) * d + fbits(l[9]) * d2;
                at = d != 0.0f ? at / d : 0.0f;
            }
        }
        diff = nrm[0] * ldir[0] + nrm[1] * ldir[1] + nrm[2] * ldir[2];
        diff = dfn == 0u ? 1.0f : dfn == 2u ? (diff > 0.0f ? diff : 0.0f) : diff;
        for (k = 0; k < 4u; k++) {
            lit[k] += col[k] * diff * at;
        }
    }
    for (k = 0; k < 4u; k++) {
        out[k] = clamp01(a[k] + lit[k]) * m[k];
    }
}

// a vertex through the transform unit: its view position, its channels, its coordinates
static void vertex_xf(Player *p, const Vtx *vt, WlGxDirectVertex *o, uint8_t *projected) {
    const uint32_t *x = p->regs.xf;
    float in[4] = {vt->pos[0], vt->pos[1], vt->pos[2], 1.0f}, view[3], n[3] = {0, 0, 0};
    uint32_t colors = x[0x1009] & 3u, gens = x[0x103F] & 15u, ch, g, k;

    memset(o, 0, sizeof *o);
    mat_apply(x, (uint32_t)vt->pos_idx * 4u, 3u, in, view);
    memcpy(o->position, view, sizeof view);
    if (vt->has_nrm) {
        // (the normal matrix of the position's index, 0x400 + 3 x index, a row of three words a row)
        unsigned r, c;
        float len;

        for (r = 0; r < 3u; r++) {
            for (c = 0; c < 3u; c++) {
                n[r] += fbits(x[(0x400u + ((uint32_t)vt->pos_idx & 31u) * 3u + r * 3u + c) & 0xFFFu]) * vt->nrm[0][c];
            }
        }
        len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len > 0.0f) {
            n[0] /= len, n[1] /= len, n[2] /= len;
        }
    }
    for (ch = 0; ch < 2u && ch < colors; ch++) {
        float c[4], a[4];

        light(p, ch, false, view, n, vt, c);
        light(p, ch, true, view, n, vt, a);
        for (k = 0; k < 3u; k++) {
            o->color[ch][k] = (uint8_t)lrintf(clamp01(c[k]) * 255.0f);
        }
        o->color[ch][3] = (uint8_t)lrintf(clamp01(a[3]) * 255.0f);
    }
    for (g = 0; g < gens && g < 8u; g++) {
        uint32_t t = x[0x1040u + g], row = (t >> 7) & 31u, kind = (t >> 4) & 7u;
        bool proj = (t >> 1) & 1u, abc1 = (t >> 2) & 1u;
        float src[4] = {0, 0, 1, 1}, out[3] = {0, 0, 1};

        if (kind != 0u) {
            approx(p, WL_GXF_APPROX_TEXGEN_KIND);
        }
        if (row == 0u) {
            memcpy(src, in, sizeof src);
        } else if (row == 1u) {
            src[0] = vt->nrm[0][0], src[1] = vt->nrm[0][1], src[2] = vt->nrm[0][2];
        } else if (row == 3u || row == 4u) {
            src[0] = vt->nrm[row - 2u][0], src[1] = vt->nrm[row - 2u][1], src[2] = vt->nrm[row - 2u][2];
        } else if (row == 2u) {
            src[0] = vt->color[0][0] / 255.0f, src[1] = vt->color[0][1] / 255.0f;
        } else if (row >= 5u && row < 13u) {
            src[0] = vt->tex[row - 5u][0], src[1] = vt->tex[row - 5u][1];
        }
        if (!abc1 && row >= 5u) {
            src[2] = 1.0f;
        }
        mat_apply(x, (uint32_t)vt->tex_idx[g] * 4u, proj ? 3u : 2u, src, out);
        if (!proj) {
            out[2] = 1.0f;
        }
        if (x[0x1012] & 1u) {
            // (dual texture: the post-transform matrix 0x500 + 4 x index, after a normalisation when bit 8 says)
            uint32_t pt = x[0x1050u + g];
            float v4[4] = {out[0], out[1], out[2], 1.0f};

            if ((pt >> 8) & 1u) {
                float len = sqrtf(v4[0] * v4[0] + v4[1] * v4[1] + v4[2] * v4[2]);
                if (len > 0.0f) {
                    v4[0] /= len, v4[1] /= len, v4[2] /= len;
                }
            }
            mat_apply(x, 0x500u + (pt & 63u) * 4u, 3u, v4, out);
        }
        o->texcoord[g][0] = out[0];
        o->texcoord[g][1] = out[1];
        o->texcoord_q[g] = out[2];
        if (proj || (x[0x1012] & 1u)) {
            *projected |= (uint8_t)(1u << g);
        }
    }
}

// ---- draws ------------------------------------------------------------------------------------------------------

static WlGxDirectPrim prim_kind(uint8_t opcode) {
    switch (opcode & 0xF8u) {
    case 0x80:
    case 0x88: return WL_GX_DIRECT_QUADS;
    case 0x90: return WL_GX_DIRECT_TRIANGLES;
    case 0x98: return WL_GX_DIRECT_TRIANGLE_STRIP;
    case 0xA0: return WL_GX_DIRECT_TRIANGLE_FAN;
    case 0xA8: return WL_GX_DIRECT_LINES;
    case 0xB0: return WL_GX_DIRECT_LINE_STRIP;
    default: return WL_GX_DIRECT_POINTS;
    }
}

static void state_make(Player *p, WlHostGxDirect *st, uint8_t projected) {
    const WlGxRegs *r = &p->regs;
    uint32_t genmode = r->bp[0], stages = ((genmode >> 10) & 15u) + 1u, s, gens = r->xf[0x103F] & 15u, g;
    uint32_t maps = 0;
    unsigned m;

    memset(st, 0, sizeof *st);
    st->layout.colors = (uint8_t)(r->xf[0x1009] & 3u);
    for (g = 0; g < gens && g < 8u; g++) {
        if ((projected >> g) & 1u) {
            st->layout.texcoords_projected |= (uint8_t)(1u << g);
        } else {
            st->layout.texcoords |= (uint8_t)(1u << g);
        }
    }
    transform_state(p, st);
    pixel_state(p, st);
    for (s = 0; s < stages; s++) {
        uint32_t tref = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u);
        if ((tref >> 6) & 1u) {
            maps |= 1u << (tref & 7u);
        }
    }
    for (s = 0; s < stages; s++) {
        uint32_t tref = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u), c = (tref >> 3) & 7u, image0;

        if (!((tref >> 6) & 1u)) {
            continue;
        }
        image0 = r->bp[map_reg(tref & 7u, 2)];
        if ((r->bp[0x30u + 2u * c] & 0xFFFFu) != (image0 & 0x3FFu) ||
            (r->bp[0x31u + 2u * c] & 0xFFFFu) != ((image0 >> 10) & 0x3FFu)) {
            approx(p, WL_GXF_APPROX_SU_SCALE);
            break;
        }
    }
    for (m = 0; m < 8u; m++) {
        bool has_tlut;

        if (((maps >> m) & 1u) && texture(p, m, &st->map_objects[m], &st->tluts[m], &has_tlut)) {
            st->map_kind[m] = WL_HOST_GX_MAP_TEXTURE;
            st->textures[m] = &st->map_objects[m];
            st->samplers[m] = st->map_objects[m].sampler;
            st->tlut_loaded[m] = has_tlut;
        }
    }
}

static void on_draw(void *user, const WlGxSoftDraw *d) {
    Player *p = user;

    if (p->opt != NULL && p->opt->draw != NULL) {
        p->opt->draw(p->opt->user, p->draw_index, p->parser.opcode, d);
    }
}

// a Z24X8 texture's depth put in its box (the last textured stage's map: GX's Z texture), as gxsoft restores depth
static void ztex_restore(Player *p, const WlHostGxDirect *st, const WlGxDirectVertex *v, uint32_t count) {
    uint32_t ztex = p->regs.bp[0xF5], genmode = p->regs.bp[0], stages = ((genmode >> 10) & 15u) + 1u, s;
    int map = -1;
    float x0 = 1e30f;

    if (((ztex >> 2) & 3u) == 0u) {
        return;
    }
    for (s = 0; s < stages; s++) {
        uint32_t tref = p->regs.bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u);
        if ((tref >> 6) & 1u) {
            map = (int)(tref & 7u);
        }
    }
    if (((ztex >> 2) & 3u) != 2u || (ztex & 3u) != 2u || map < 0 || st->map_kind[map] != WL_HOST_GX_MAP_TEXTURE ||
        p->ren->restore == NULL || !st->orthographic) {
        approx(p, WL_GXF_APPROX_ZTEX);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        float sx = st->projection[0][0] * v[i].position[0] + st->projection[0][3];
        float px = st->viewport[0] + (sx + 1.0f) * 0.5f * st->viewport[2];
        x0 = px < x0 ? px : x0;
    }
    approx(p, WL_GXF_APPROX_ZTEX_RESTORE);
    p->ren->restore(p->ren->user, NULL, wl_host_gx_tex_image(&st->map_objects[map]), (int)lrintf(x0),
                    st->map_objects[map].width, st->map_objects[map].height);
}

// the state a draw is made with, as text (WlGxfOptions.state): the registers as GX holds them, named
static void state_text(Player *p, uint8_t opcode, const WlGxDirectVertex *v, uint32_t count, const uint8_t *raw,
                       uint32_t raw_size, char *buf, size_t size) {
    const WlGxDirectVertex *v0 = &v[0];
    const WlGxRegs *r = &p->regs;
    const uint32_t *x = r->xf;
    uint32_t genmode = r->bp[0], stages = ((genmode >> 10) & 15u) + 1u, s, k;
    size_t n = 0;
    int c[4];

#define ST_PUT(...)                                                                                                    \
    do {                                                                                                               \
        if (n < size) {                                                                                                \
            int w_ = snprintf(buf + n, size - n, __VA_ARGS__);                                                         \
            n += w_ > 0 ? (size_t)w_ : 0u;                                                                             \
        }                                                                                                              \
    } while (0)
    ST_PUT("  op 0x%02x genmode %08x (stages %u, texgens %u, colours %u, indirect %u, cull %u) | z %03x blend %04x "
           "alphacmp %06x pe %02x dstalpha %03x fog %06x/%06x ztex %u/%u scissor %06x %06x offset %05x | efb_alpha "
           "%u\n",
           (unsigned)opcode, (unsigned)genmode, (unsigned)stages, (unsigned)(genmode & 15u),
           (unsigned)((genmode >> 4) & 7u), (unsigned)((genmode >> 16) & 7u), (unsigned)((genmode >> 14) & 3u),
           (unsigned)r->bp[0x40], (unsigned)r->bp[0x41], (unsigned)r->bp[0xF3], (unsigned)r->bp[0x43],
           (unsigned)r->bp[0x42], (unsigned)r->bp[0xF1], (unsigned)r->bp[0xF2], (unsigned)(r->bp[0xF5] & 3u),
           (unsigned)((r->bp[0xF5] >> 2) & 3u), (unsigned)r->bp[0x20], (unsigned)r->bp[0x21],
           (unsigned)r->bp[0x59], (unsigned)p->efb_alpha);
    for (s = 0; s < stages; s++) {
        uint32_t tref = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u), ce = r->bp[0xC0u + 2u * s],
                 ae = r->bp[0xC1u + 2u * s], ksel = r->bp[0xF6u + s / 2u] >> ((s & 1u) ? 14u : 4u);
        static const char *const cin[16] = {"cprev", "aprev", "c0", "a0", "c1", "a1", "c2", "a2",
                                            "texc", "texa", "rasc", "rasa", "one", "half", "konst", "zero"};
        static const char *const ain[8] = {"aprev", "a0", "a1", "a2", "texa", "rasa", "konst", "zero"};

        ST_PUT("  stage %u: map %d coord %d chan %u | c (%s,%s,%s,%s) %s bias %u scale %u clamp %u -> %u | "
               "a (%s,%s,%s,%s) %s bias %u scale %u clamp %u -> %u | ksel c%u a%u swap ras %u tex %u\n",
               (unsigned)s, (tref >> 6) & 1u ? (int)(tref & 7u) : -1, (tref >> 6) & 1u ? (int)((tref >> 3) & 7u) : -1,
               (unsigned)((tref >> 7) & 7u), cin[(ce >> 12) & 15u], cin[(ce >> 8) & 15u], cin[(ce >> 4) & 15u],
               cin[ce & 15u], (ce >> 18) & 1u ? "sub" : "add", (unsigned)((ce >> 16) & 3u),
               (unsigned)((ce >> 20) & 3u), (unsigned)((ce >> 19) & 1u), (unsigned)((ce >> 22) & 3u),
               ain[(ae >> 13) & 7u], ain[(ae >> 10) & 7u], ain[(ae >> 7) & 7u], ain[(ae >> 4) & 7u],
               (ae >> 18) & 1u ? "sub" : "add", (unsigned)((ae >> 16) & 3u), (unsigned)((ae >> 20) & 3u),
               (unsigned)((ae >> 19) & 1u), (unsigned)((ae >> 22) & 3u), (unsigned)(ksel & 31u),
               (unsigned)((ksel >> 5) & 31u), (unsigned)(ae & 3u), (unsigned)((ae >> 2) & 3u));
    }
    ST_PUT("  konst");
    for (k = 0; k < 4u; k++) {
        tev_color(r->tev_konst, k, c);
        ST_PUT(" %d,%d,%d,%d", c[0], c[1], c[2], c[3]);
    }
    ST_PUT(" | regs");
    for (k = 0; k < 4u; k++) {
        tev_color(r->tev_reg, k, c);
        ST_PUT(" %d,%d,%d,%d", c[0], c[1], c[2], c[3]);
    }
    ST_PUT("\n");
    for (k = 0; k < 8u; k++) {
        uint32_t image0 = r->bp[map_reg(k, 2)], address = 0, bytes;
        bool used = false;

        for (s = 0; s < stages; s++) {
            uint32_t tref = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u);
            used |= ((tref >> 6) & 1u) && (tref & 7u) == k;
        }
        if (!used) {
            continue;
        }
        bytes = wl_gx_regs_texture_bytes(r, k, &address);
        ST_PUT("  map %u: %ux%u format %u at %08x (%u bytes) mode0 %06x mode1 %06x tlut %06x\n", (unsigned)k,
               (unsigned)((image0 & 0x3FFu) + 1u), (unsigned)(((image0 >> 10) & 0x3FFu) + 1u),
               (unsigned)((image0 >> 20) & 15u), (unsigned)address, (unsigned)bytes, (unsigned)r->bp[map_reg(k, 0)],
               (unsigned)r->bp[map_reg(k, 1)], (unsigned)r->bp[map_reg(k, 6)]);
    }
    // (the setup unit's scale of each coordinate a stage reads, BP 0x30 + 2n / 0x31 + 2n: the size less one GX turns
    // a normalized coordinate into texels by, which libogc's __SetSURegs sets from the map the stage reads)
    ST_PUT("  su:");
    for (k = 0; k < 8u; k++) {
        bool used = false;

        for (s = 0; s < stages; s++) {
            uint32_t tref = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u);
            used |= ((tref >> 6) & 1u) && ((tref >> 3) & 7u) == k;
        }
        if (used) {
            ST_PUT(" coord %u %ux%u", (unsigned)k, (unsigned)(r->bp[0x30u + 2u * k] & 0xFFFFu) + 1u,
                   (unsigned)(r->bp[0x31u + 2u * k] & 0xFFFFu) + 1u);
        }
    }
    ST_PUT("\n");
    ST_PUT("  xf: colours %u, ctrl c %08x %08x a %08x %08x, mat %08x %08x, amb %08x %08x, texgens %u dual %u:",
           (unsigned)(x[0x1009] & 3u), (unsigned)x[0x100E], (unsigned)x[0x100F], (unsigned)x[0x1010],
           (unsigned)x[0x1011], (unsigned)x[0x100C], (unsigned)x[0x100D], (unsigned)x[0x100A], (unsigned)x[0x100B],
           (unsigned)(x[0x103F] & 15u), (unsigned)(x[0x1012] & 1u));
    for (k = 0; k < (x[0x103F] & 15u) && k < 8u; k++) {
        ST_PUT(" %08x/%03x", (unsigned)x[0x1040u + k], (unsigned)x[0x1050u + k]);
    }
    // (the vertex descriptor, CP 0x50 and 0x60: each attribute's mode, 1 direct, 2 and 3 indexed: through the vertex
    // cache, GX.pdf 4.5 p23, and its array, CP 0xA0 + n and 0xB0 + n)
    ST_PUT("\n  vcd %08x %08x:", (unsigned)p->regs.cp[0x50], (unsigned)p->regs.cp[0x60]);
    for (k = 0; k < 12u; k++) {
        static const uint8_t shift[12] = {9, 11, 13, 15, 0, 2, 4, 6, 8, 10, 12, 14};
        uint32_t mode = ((k < 4u ? p->regs.cp[0x50] : p->regs.cp[0x60]) >> shift[k]) & 3u;

        if (mode >= 2u) {
            ST_PUT(" array %u at %08x/%u", (unsigned)k, (unsigned)(p->regs.cp[0xA0u + k] & 0x3FFFFFFFu),
                   (unsigned)(p->regs.cp[0xB0u + k] & 0xFFFu));
        }
    }
    ST_PUT("\n  vertex 0: pos %.3f %.3f %.3f col0 %u,%u,%u,%u col1 %u,%u,%u,%u", v0->position[0], v0->position[1],
           v0->position[2], v0->color[0][0], v0->color[0][1], v0->color[0][2], v0->color[0][3], v0->color[1][0],
           v0->color[1][1], v0->color[1][2], v0->color[1][3]);
    for (k = 0; k < (x[0x103F] & 15u) && k < 8u; k++) {
        ST_PUT(" t%u %.4f,%.4f,%.4f", (unsigned)k, v0->texcoord[k][0], v0->texcoord[k][1], v0->texcoord_q[k]);
    }
    ST_PUT("\n");
    // (a draw of at most 192 vertices: each one, where the viewport puts it, its colours and coordinates, its bytes)
    for (uint32_t i = 0; i < count && count <= 192u; i++) {
        const WlGxDirectVertex *vi = &v[i];
        const float(*pm)[4] = p->st.projection;
        float cx = pm[0][0] * vi->position[0] + pm[0][2] * vi->position[2] + pm[0][3];
        float cy = pm[1][1] * vi->position[1] + pm[1][2] * vi->position[2] + pm[1][3];
        float cw = p->st.orthographic ? 1.0f : -vi->position[2];

        ST_PUT("  v%u: view %.4f,%.4f,%.4f efb %.1f,%.1f w %.3f col0 %u,%u,%u,%u col1 %u,%u,%u,%u", (unsigned)i,
               vi->position[0], vi->position[1], vi->position[2],
               p->st.viewport[0] + (cx / cw + 1.0f) * 0.5f * p->st.viewport[2],
               p->st.viewport[1] + (1.0f - cy / cw) * 0.5f * p->st.viewport[3], cw, vi->color[0][0], vi->color[0][1],
               vi->color[0][2], vi->color[0][3], vi->color[1][0], vi->color[1][1], vi->color[1][2], vi->color[1][3]);
        for (k = 0; k < (x[0x103F] & 15u) && k < 8u; k++) {
            ST_PUT(" t%u %.4f,%.4f", (unsigned)k, vi->texcoord[k][0], vi->texcoord[k][1]);
        }
        ST_PUT(" |");
        for (k = 0; k < raw_size && k < 48u; k++) {
            ST_PUT("%s%02x", k % 4u == 0u ? " " : "", raw[i * raw_size + k]);
        }
        ST_PUT("\n");
    }
#undef ST_PUT
}

static void on_primitive(void *user, uint8_t opcode, uint32_t count, const uint8_t *vertices, uint32_t size) {
    Player *p = user;
    WlTevProgram tev;
    uint8_t projected = 0;
    uint32_t i;

    p->out->primitives++;
    p->out->vertices += count;
    if (p->stopped || count == 0u) {
        return;
    }
    if (p->opt != NULL && p->opt->leave != NULL && p->opt->leave(p->opt->user, p->draw_index)) {
        p->draw_index++;
        p->stopped = p->opt->stop_after != 0u && p->draw_index >= p->opt->stop_after;
        return;
    }
    if (count > p->verts_cap) {
        WlGxDirectVertex *grown = realloc(p->verts, count * sizeof *grown);
        if (grown == NULL) {
            return;
        }
        p->verts = grown;
        p->verts_cap = count;
    }
    for (i = 0; i < count; i++) {
        Vtx vt;

        vertex_read(p, opcode & 7u, vertices + i * size, &vt);
        vertex_xf(p, &vt, &p->verts[i], &projected);
    }
    p->draw_stale = false;
    state_make(p, &p->st, projected);
    if (p->tmem != NULL) {
        uint32_t genmode = p->regs.bp[0], stages = ((genmode >> 10) & 15u) + 1u;
        uint8_t maps = 0;

        for (uint32_t s = 0; s < stages; s++) {
            uint32_t tref = p->regs.bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u);
            maps |= (uint8_t)(((tref >> 6) & 1u) << (tref & 7u));
        }
        wl_gxf_tmem_draw_done(p->tmem, &p->regs, maps, p->draw_index);
        p->out->tmem_draws_stale += p->draw_stale ? 1u : 0u;
    }
    if (p->vcache != NULL) {
        wl_gxf_vcache_draw_done(p->vcache);
    }
    if (p->opt != NULL && p->opt->state != NULL) {
        static char text[16384];

        state_text(p, opcode, p->verts, count, vertices, size, text, sizeof text);
        p->opt->state(p->opt->user, p->draw_index, text);
    }
    tev_program(p, &tev);
    wl_host_tev_set_last(&tev);
    wl_host_gx_direct_set(&p->st);
    if (prim_kind(opcode) == WL_GX_DIRECT_LINES || prim_kind(opcode) == WL_GX_DIRECT_LINE_STRIP ||
        prim_kind(opcode) == WL_GX_DIRECT_POINTS) {
        approx(p, WL_GXF_APPROX_LINE_WIDTH);
    }
    if (p->ren->draw != NULL) {
        p->ren->draw(p->ren->user, prim_kind(opcode), p->verts, count);
    }
    ztex_restore(p, &p->st, p->verts, count);
    p->draw_index++;
    if (p->opt != NULL && p->opt->stop_after != 0u && p->draw_index >= p->opt->stop_after) {
        p->stopped = true;
    }
}

// ---- copies, clears, loads ----------------------------------------------------------------------------------------

static void efb_copy(Player *p, uint32_t v) {
    const WlGxRegs *r = &p->regs;
    uint32_t tl = r->bp[0x49], wh = r->bp[0x4A], x = tl & 0x3FFu, y = (tl >> 10) & 0x3FFu, w = (wh & 0x3FFu) + 1u,
             h = ((wh >> 10) & 0x3FFu) + 1u, dst = (r->bp[0x4B] & 0xFFFFFFu) << 5;
    bool disp = (v >> 14) & 1u, clear = (v >> 11) & 1u, half = (v >> 9) & 1u, intensity = (v >> 15) & 1u;
    uint32_t format = ((v >> 4) & 7u) | (v & 8u);
    bool z = (r->bp[0x43] & 7u) == 3u;

    if (p->stopped) {
        return;
    }
    p->out->copies++;
    if (!disp) {
        unsigned fmt;
        uint32_t bytes;
        uint8_t *m;

        // (the copy's formats: 0-3 the intensities (with the YUV bit) or R4/R8/RA4/RA8, 4 RGB565, 5 RGB5A3, 6
        // RGBA8 or, from a Z24 EFB, Z24X8)
        if (z) {
            fmt = format == 6u ? WL_HOST_GX_COPY_Z24X8 : 0xFFFFu;
        } else if (format <= 3u && intensity) {
            static const uint8_t k[4] = {WL_GX_TEX_I4, WL_GX_TEX_I8, WL_GX_TEX_IA4, WL_GX_TEX_IA8};
            fmt = k[format];
        } else if (format >= 4u && format <= 6u) {
            fmt = format;
        } else {
            fmt = 0xFFFFu;
        }
        if (half) {
            approx(p, WL_GXF_APPROX_COPY_HALF);
        }
        bytes = (uint32_t)wl_gx_tex_bytes(fmt == WL_HOST_GX_COPY_Z24X8 ? WL_GX_TEX_RGBA8 : (WlGxTexFormat)(fmt & 15u), w,
                                          h);
        m = fmt != 0xFFFFu ? mem_at(p, dst, bytes) : NULL;
        if (m == NULL || p->ren->copy == NULL) {
            approx(p, WL_GXF_APPROX_COPY_FORMAT);
        } else {
            p->ren->copy(p->ren->user, (int)x, (int)y, w, h, m, fmt, false);
            for (unsigned i = 0; i < p->bands; i++) {
                if (p->band_addr[i] == dst) {
                    p->band[i].done = true;
                    p->band[i].w = w;
                    p->band[i].rows = h;
                }
            }
        }
    }
    if (clear && p->ren->clear != NULL) {
        // (the copy's rectangle cleared to the copy-clear colour and depth, as the updates let: within the scissor
        // of the rectangle itself)
        WlHostGxDirect st = p->st;
        bool cu = (r->bp[0x41] >> 3) & 1u, au = (r->bp[0x41] >> 4) & 1u, zu = (r->bp[0x40] >> 4) & 1u;

        if (cu != au) {
            approx(p, WL_GXF_APPROX_CLEAR_SPLIT);
        }
        st.scissor[0] = x, st.scissor[1] = y, st.scissor[2] = w, st.scissor[3] = h;
        wl_host_gx_direct_set(&st);
        p->ren->clear(p->ren->user, cu || au, zu, clear_rgba(r), (float)(r->bp[0x51] & 0xFFFFFFu) / 16777215.0f,
                      (int)x, (int)y, (int)w, (int)h);
        wl_host_gx_direct_set(&p->st);
        p->out->clears++;
    }
}

static void on_bp(void *user, uint32_t reg, uint32_t old, uint32_t v) {
    Player *p = user;
    const WlGxRegs *r = &p->regs;

    (void)old;
    wl_gxf_tmem_bp(p->tmem, r, reg, v);
    switch (reg) {
    case 0x43: {
        bool alpha = (v & 7u) == 1u;
        if (alpha != p->efb_alpha && p->ren->efb_alpha != NULL) {
            p->ren->efb_alpha(p->ren->user, alpha);
        }
        p->efb_alpha = alpha;
        break;
    }
    case 0x52: efb_copy(p, v); break;
    case 0x65: {
        // (a TLUT load: count x 32 bytes from BP 0x64's address into TMEM's high bank at offset x 512)
        uint32_t address = (r->bp[0x64] & 0xFFFFFFu) << 5, bytes = ((v >> 10) & 0x7FFu) * 32u, off = (v & 0x3FFu) * 512u;
        const uint8_t *m = mem_at(p, address, bytes);

        p->out->tlut_loads++;
        if (m != NULL) {
            tlut_write(p, off, m, bytes, TLUT_FROM_LOAD);
        }
        break;
    }
    case 0x66:
        p->out->invalidates++;
        if (p->opt != NULL && p->opt->invalidate != NULL) {
            p->opt->invalidate(p->opt->user, p->draw_index, (v & 0x1FFu) << 11, 2048u << ((v >> 9) & 15u));
        }
        if (p->ren->texture_invalidate != NULL) {
            p->ren->texture_invalidate(p->ren->user);
        }
        break;
    default: break;
    }
}

// ---- pictures ---------------------------------------------------------------------------------------------------

// GX's RGBA8 tiles (4x4 texels: 32 bytes of AR pairs, 32 of GB) of w x h into rows at `out` (stride w)
static void rgba8_untile(const uint8_t *tiles, uint32_t w, uint32_t h, uint8_t *out) {
    uint32_t tx, ty, i, tiles_w = (w + 3u) / 4u;

    for (ty = 0; ty < (h + 3u) / 4u; ty++) {
        for (tx = 0; tx < tiles_w; tx++) {
            const uint8_t *t = tiles + (ty * tiles_w + tx) * 64u;

            for (i = 0; i < 16u; i++) {
                uint32_t px = tx * 4u + (i & 3u), py = ty * 4u + (i >> 2);
                uint8_t *o;

                if (px >= w || py >= h) {
                    continue;
                }
                o = out + ((size_t)py * w + px) * 4u;
                o[3] = t[2u * i];
                o[0] = t[2u * i + 1u];
                o[1] = t[32u + 2u * i];
                o[2] = t[32u + 2u * i + 1u];
            }
        }
    }
}

static void compare(WlGxfResult *o) {
    uint64_t sum = 0;
    size_t i, n = (size_t)o->width * o->height;

    o->box[0] = o->box[1] = 0xFFFFFFFFu;
    o->box[2] = o->box[3] = 0;
    for (i = 0; i < n; i++) {
        const uint8_t *a = o->player + i * 4u, *b = o->picture + i * 4u;
        uint32_t d = 0, k;

        for (k = 0; k < 3u; k++) {
            uint32_t e = a[k] > b[k] ? (uint32_t)(a[k] - b[k]) : (uint32_t)(b[k] - a[k]);
            sum += e;
            d = e > d ? e : d;
        }
        if (d != 0u) {
            uint32_t x = (uint32_t)(i % o->width), y = (uint32_t)(i / o->width);

            o->differ++;
            o->max_diff = d > o->max_diff ? d : o->max_diff;
            o->box[0] = x < o->box[0] ? x : o->box[0];
            o->box[1] = y < o->box[1] ? y : o->box[1];
            o->box[2] = x > o->box[2] ? x : o->box[2];
            o->box[3] = y > o->box[3] ? y : o->box[3];
        }
    }
    o->mean_diff = n != 0u ? (double)sum / (double)(n * 3u) : 0.0;
}

// ---- the file ---------------------------------------------------------------------------------------------------

static void load_state(Player *p, const uint8_t *b, uint32_t n) {
    uint32_t at = 0, k;
    uint32_t *parts[8] = {p->regs.bp, p->regs.cp, p->regs.xf, p->regs.bp_known,
                          p->regs.cp_known, p->regs.xf_known, p->regs.tev_reg, p->regs.tev_konst};
    const uint32_t counts[8] = {256u, 256u, WL_GX_XF_WORDS, 8u, 8u, WL_GX_XF_KNOWN_WORDS, 8u, 8u};

    for (unsigned i = 0; i < 8u; i++) {
        uint32_t c = counts[i];

        if (i < 3u) {
            if (at + 4u > n) {
                return;
            }
            c = wl_rd_le32(b + at);
            at += 4u;
            c = c > counts[i] ? counts[i] : c;
        }
        for (k = 0; k < c && at + 4u <= n; k++, at += 4u) {
            parts[i][k] = wl_rd_le32(b + at);
        }
    }
}

// another recording's 'T' records into TMEM (WlGxfOptions.tluts; a file that is not a recording: none)
static void other_tluts_put(Player *p, const uint8_t *file, size_t bytes) {
    size_t at = 12;

    if (bytes < 12u || memcmp(file, "WLGXFIFO", 8) != 0) {
        return;
    }
    while (at + 5u <= bytes) {
        uint32_t n = wl_rd_le32(file + at + 1);

        if (n > bytes - at - 5u) {
            return;
        }
        if (file[at] == 'T') {
            tlut_record(p, file + at + 5, n, true);
        }
        at += 5u + n;
    }
}

WlResult wl_gxf_play(const uint8_t *file, size_t bytes, const WlGxfOptions *opt, WlGxfResult *out) {
    static Player player;
    Player *p = &player;
    WlGxParseHooks hooks;
    WlGxSoftConfig cfg;
    size_t at = 12;
    const uint8_t *q[BANDS_MAX];
    uint32_t q_bytes[BANDS_MAX], qn = 0, pic_w = 0, pic_left = 0, pic_flags = 0;
    bool pic_judged = false; // ('P' with the recorder's flags: its bands filled before the copy)
    bool other_tluts = false; // (WlGxfOptions.tluts put in TMEM: before the first record after 'I', 'S' and 'T')
    WlResult res = WL_OK;

    memset(out, 0, sizeof *out);
    if (bytes < 12u || memcmp(file, "WLGXFIFO", 8) != 0) {
        return WL_ERR_FORMAT;
    }
    if (wl_rd_le32(file + 8) != WL_GX_RECORD_VERSION) {
        return WL_ERR_VERSION;
    }
    memset(p, 0, sizeof *p);
    p->out = out;
    p->opt = opt;
    p->mem1 = calloc(1, MEM1_BYTES);
    p->mem2 = calloc(1, MEM2_BYTES);
    p->tlut_line = calloc(TLUT_LINES, sizeof *p->tlut_line);
    p->tlut_from = calloc(TLUT_LINES, 1);
    if (opt != NULL && opt->tmem != WL_GXF_TMEM_OFF) {
        p->tmem = wl_gxf_tmem_new(opt->tmem == WL_GXF_TMEM_CAPACITY);
        if (opt->tmem_tag_bits != 0u) {
            wl_gxf_tmem_tag_bits(p->tmem, opt->tmem_tag_bits);
        }
    }
    if (opt != NULL && opt->vcache != WL_GXF_VCACHE_OFF) {
        p->vcache = wl_gxf_vcache_new(opt->vcache_sets, opt->vcache_ways);
        if (p->vcache != NULL && opt->vcache_tag_bits != 0u) {
            wl_gxf_vcache_tag_bits(p->vcache, opt->vcache_tag_bits);
        }
    }
    if (p->mem1 == NULL || p->mem2 == NULL || p->tlut_line == NULL || p->tlut_from == NULL ||
        (opt != NULL && opt->tmem != WL_GXF_TMEM_OFF && p->tmem == NULL) ||
        (opt != NULL && opt->vcache != WL_GXF_VCACHE_OFF && p->vcache == NULL)) {
        res = WL_ERR_NOMEM;
        goto done;
    }
    wl_gx_regs_init(&p->regs);
    memset(&hooks, 0, sizeof hooks);
    hooks.user = p;
    hooks.bp = on_bp;
    hooks.primitive = on_primitive;
    hooks.read = on_read;
    hooks.command = on_command;
    hooks.indexed = on_indexed;
    wl_gx_parser_init(&p->parser, &p->regs, &hooks);
    memset(&cfg, 0, sizeof cfg);
    cfg.draw = on_draw;
    cfg.user = p;
    if (!wl_gx_ready()) {
        (void)wl_gx_init();
    }
    if ((res = wl_gxsoft_attach(&cfg)) != WL_OK) {
        goto done;
    }
    p->ren = wl_host_gx_renderer();
    g_p = p;
    while (at + 5u <= bytes) {
        char tag = (char)file[at];
        uint32_t n = wl_rd_le32(file + at + 1);
        const uint8_t *b = file + at + 5;

        if (n > bytes - at - 5u) {
            res = WL_ERR_FORMAT;
            break;
        }
        out->records++;
        if (!other_tluts && tag != 'I' && tag != 'S' && tag != 'T') {
            other_tluts = true;
            if (opt != NULL && opt->tluts != NULL) {
                other_tluts_put(p, opt->tluts, opt->tluts_bytes);
            }
        }
        switch (tag) {
        case 'I': {
            size_t k = n < sizeof out->info - 1u ? n : sizeof out->info - 1u;
            memcpy(out->info, b, k);
            out->info[k] = '\0';
            break;
        }
        case 'S':
            load_state(p, b, n);
            // (the EFB as the display copy before the frame left it: its clear colour and the far depth)
            p->efb_alpha = (p->regs.bp[0x43] & 7u) == 1u;
            if (p->ren->efb_alpha != NULL) {
                p->ren->efb_alpha(p->ren->user, p->efb_alpha);
            }
            if (p->ren->frame_begin != NULL) {
                p->ren->frame_begin(p->ren->user, clear_rgba(&p->regs));
            }
            break;
        case 'T':
            tlut_record(p, b, n, false);
            break;
        case 'M':
            if (n >= 4u) {
                uint8_t *m = mem_at(p, wl_rd_le32(b), n - 4u);
                if (m != NULL) {
                    memcpy(m, b + 4, n - 4u);
                    if (p->vcache != NULL) {
                        wl_gxf_vcache_memory(p->vcache, wl_rd_le32(b), n - 4u);
                    }
                }
                out->memory_records++;
            }
            break;
        case 'C':
            out->command_bytes += n;
            (void)wl_gx_parser_feed(&p->parser, b, n);
            break;
        case 'B':
            if (n >= 8u) {
                uint32_t c = wl_rd_le32(b);
                p->band_rows = wl_rd_le32(b + 4);
                for (uint32_t i = 0; i < c && i < BANDS_MAX && 8u + 4u * i + 4u <= n; i++) {
                    p->band_addr[i] = wl_rd_le32(b + 8u + 4u * i);
                    p->bands = i + 1u;
                }
            }
            break;
        case 'P':
            if (n >= 12u) {
                pic_w = wl_rd_le32(b);
                out->console = true;
                if (n >= 28u) {
                    pic_flags = wl_rd_le32(b + 12);
                    pic_left = wl_rd_le32(b + 24);
                    pic_judged = true;
                } else {
                    const char *k = strstr(out->info, "picture_x ");
                    pic_left = k != NULL ? (uint32_t)strtoul(k + 10, NULL, 10) : 0u; // (an older 'P': the 'I' text)
                }
            }
            break;
        case 'Q':
            if (qn < BANDS_MAX) {
                q[qn] = b;
                q_bytes[qn++] = n;
            }
            break;
        case 'E': out->ended = true; break;
        default: break;
        }
        at += 5u + n;
    }
    out->parse_bad = p->parser.bad;
    out->unknown_size = p->parser.unknown_size;
    out->lists = p->parser.lists;
    {
        // the player's picture: the console picture's copies as the player made them (their widths and rows), or the
        // EFB as the draws left it
        uint32_t w = 0, h = 0, i, row = 0;

        for (i = 0; i < p->bands && p->band[i].done; i++) {
            w = i == 0u ? p->band[0].w : w;
            if (p->band[i].w != w) {
                break;
            }
            h += p->band[i].rows;
        }
        if (h != 0u && (opt == NULL || opt->stop_after == 0u)) {
            out->width = w;
            out->height = h;
            out->player = calloc((size_t)w * h, 4);
            out->picture = out->console && qn >= i ? calloc((size_t)w * h, 4) : NULL;
            if (out->console) {
                // (the console's bands judged as the recorder judged them: its flags, and the player's own look; the
                // bands the player's copies did not reach, or reached at another width, the recording's own fault)
                out->console_flags = pic_flags | (i < p->bands && !p->band[i].done ? WL_GX_PICTURE_NOT_COPIED : 0u) |
                                     (i < p->bands && p->band[i].done ? WL_GX_PICTURE_WIDTHS : 0u) |
                                     (qn < i ? WL_GX_PICTURE_NOT_COPIED : 0u);
            }
            for (uint32_t k = 0; k < i && out->player != NULL; k++) {
                uint32_t rows = p->band[k].rows, tb = (uint32_t)wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, rows);
                const uint8_t *m = mem_at(p, p->band_addr[k], tb);

                if (m != NULL) {
                    rgba8_untile(m, w, rows, out->player + (size_t)row * w * 4u);
                }
                if (out->picture != NULL && q_bytes[k] >= tb) {
                    uint32_t f = wl_gx_picture_band_check(q[k], q_bytes[k], rows, w, pic_w, pic_left, pic_judged);
                    uint8_t *dst = out->picture + (size_t)row * w * 4u;

                    out->console_flags |= f;
                    if ((f & WL_GX_PICTURE_WIDENED) != 0u) {
                        // (widened in place by a shot's wl_gx_shot_done: pic_w wide rows, the copy's from pic_left)
                        uint8_t *wide = malloc((size_t)pic_w * rows * 4u);
                        if (wide != NULL) {
                            rgba8_untile(q[k], pic_w, rows, wide);
                            for (uint32_t y = 0; y < rows; y++) {
                                memcpy(dst + (size_t)y * w * 4u, wide + ((size_t)y * pic_w + pic_left) * 4u,
                                       (size_t)w * 4u);
                            }
                            free(wide);
                        }
                        out->console_widened++;
                    } else {
                        rgba8_untile(q[k], w, rows, dst);
                    }
                } else if (out->picture != NULL) {
                    out->console_flags |= WL_GX_PICTURE_NOT_WRITTEN; // (a band shorter than its copy)
                }
                row += rows;
            }
            if (out->console_widened != 0u && out->console_widened < i) {
                out->console_flags |= WL_GX_PICTURE_OVERWRITTEN; // (some bands widened, some not: a widening raced)
            }
            if (out->picture != NULL) {
                compare(out);
            }
        } else {
            const uint8_t *efb = wl_gxsoft_efb();

            if (out->console && (opt == NULL || opt->stop_after == 0u)) {
                out->console_flags = pic_flags | WL_GX_PICTURE_NOT_COPIED; // (no band's copy in the commands)
            }

            out->width = WL_GXSOFT_EFB_WIDTH;
            out->height = WL_GXSOFT_EFB_HEIGHT;
            out->player = efb != NULL ? malloc((size_t)out->width * out->height * 4u) : NULL;
            if (out->player != NULL) {
                memcpy(out->player, efb, (size_t)out->width * out->height * 4u);
            }
        }
    }
    wl_gxsoft_detach();
    if (p->tmem != NULL) {
        const WlGxfTmemStats *ts = wl_gxf_tmem_stats(p->tmem);

        out->tmem_maps_stale = ts->maps_stale;
        out->tmem_invalidates = ts->invalidates;
        out->tmem_tlut_into_cache = ts->tlut_into_cache;
        out->tmem_region_overlaps = ts->region_overlaps;
        out->tmem_lines_read = ts->lines_read;
        out->tmem_lines_hit = ts->lines_hit;
        out->tmem_lines_stale = ts->lines_stale;
        out->tmem_lines_invalidated = ts->lines_invalidated;
        out->tmem_lines_evicted = ts->lines_evicted;
        out->tmem_lines_alias = ts->lines_alias;
        out->tmem_lines_rewritten = ts->lines_rewritten;
        out->tmem_maps_rewritten = ts->maps_rewritten;
        wl_gxf_tmem_regions_text(p->tmem, out->tmem_regions, sizeof out->tmem_regions);
    }
    if (p->vcache != NULL) {
        wl_gxf_vcache_stats(p->vcache, &out->vcache);
    }
done:
    wl_gxf_tmem_free(p->tmem);
    wl_gxf_vcache_free(p->vcache);
    wl_gx_parser_free(&p->parser);
    free(p->verts);
    free(p->mem1);
    free(p->mem2);
    free(p->tlut_line);
    free(p->tlut_from);
    g_p = NULL;
    return res;
}

void wl_gxf_result_free(WlGxfResult *r) {
    free(r->player);
    free(r->picture);
    r->player = r->picture = NULL;
}
