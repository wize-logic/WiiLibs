// SPDX-License-Identifier: MIT
// xbox/gpu/nv2a_texverify: each fault the texture checks are for, planted and found. A layout
// breaking GX's rules for mip chains (sizes, offsets, levels, powers of two, alignment, TLUT
// entries); an image GX samples changed behind the cache (found by its re-conversion, the guest's
// bytes unchanged) and a guest texture rewritten while the cache answered with its old image (a
// stale hit); a TLUT changed and two colour-indexed stages whose slots clash; an image written
// after GX's texture cache was last invalidated and drawn (a stale-TMEM fault) and the same with
// the invalidate between; the sampled mode's rate.
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "nv2a_test_util.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/platform.h"
#include "xbox/gpu/nv2a_texcache.h"
#include "xbox/gpu/nv2a_texture.h"
#include "xbox/gpu/nv2a_texverify.h"
#include "xbox/gpu/xbox_tex.h"

#define TEX_AT 0x100000u
#define PALETTE_AT 0x180000u

// a swizzled A8R8G8B8 texture of `side` texels a side with `levels` levels at TEX_AT, its texels a
// pattern
static void argb_texture(TGuest *g, WlNv2aTexture *t, uint32_t side, uint32_t levels) {
    uint32_t l, bytes = 0, i;

    memset(t, 0, sizeof *t);
    t->phys = TEX_AT;
    t->format_word = 0x1234u + side + levels;
    t->color = WL_NV2A_TEX_SZ_A8R8G8B8;
    t->known = 1;
    t->swizzled = 1;
    t->width = t->height = side;
    t->depth = 1;
    t->levels = levels;
    t->texel_bytes = 4;
    for (l = 0; l < levels; l++) {
        uint32_t s = side >> l ? side >> l : 1u;
        bytes += s * s * 4u;
    }
    t->total_bytes = t->face_bytes = bytes;
    for (i = 0; i < bytes; i++) {
        g->ram[TEX_AT + i] = (uint8_t)(i * 13u + 7u);
    }
}

// a swizzled P8 texture (16x16, `entries` palette entries) at `at`, its palette at `palette`
static void p8_texture(TGuest *g, WlNv2aTexture *t, uint32_t at, uint32_t palette, uint32_t entries,
                       uint8_t seed) {
    uint32_t i;

    memset(t, 0, sizeof *t);
    t->phys = at;
    t->format_word = 0x8800u + at;
    t->color = WL_NV2A_TEX_SZ_I8_A8R8G8B8;
    t->known = 1;
    t->swizzled = 1;
    t->width = t->height = 16;
    t->depth = 1;
    t->levels = 1;
    t->texel_bytes = 1;
    t->total_bytes = t->face_bytes = 256;
    t->palette_phys = palette;
    t->palette_entries = entries;
    for (i = 0; i < 256; i++) {
        g->ram[at + i] = (uint8_t)(i % entries);
    }
    for (i = 0; i < 4u * entries; i++) {
        g->ram[palette + i] = (uint8_t)(i * 3u + seed);
    }
}

static void cache_init(WlNv2aTexCache *cache) {
    WlNv2aTexCacheConfig cfg;

    memset(&cfg, 0, sizeof cfg);
    cfg.budget = 1u << 20;
    wl_nv2a_texcache_init(cache, &cfg);
}

TEST layouts_against_gx_rules(void) {
    WlNv2aTexture t;
    WlNv2aGxLayout l, bad;
    TGuest g;
    static uint8_t image[64] __attribute__((aligned(32)));

    g.ram = malloc(T_RAM);
    ASSERT(g.ram != NULL);
    // a whole chain, 32x32 down to 1x1: no fault
    argb_texture(&g, &t, 32, 6);
    ASSERT(wl_nv2a_texture_layout(&t, true, &l));
    ASSERT_EQ(6u, l.levels);
    ASSERT_EQ(0u, wl_nv2a_texverify_layout_faults(&t, &l, image));
    // its bytes one tile short, a level too many, a chain not a power of two, an image off its 32
    // bytes
    bad = l;
    bad.image_bytes -= 32u;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_BYTES);
    bad = l;
    bad.levels = 7;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_LEVELS);
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_GUEST);
    bad = l;
    bad.width = 24;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_POW2);
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &l, image + 4) & WL_NV2A_TEXVERIFY_L_ALIGN);
    // the first GX level said to be the guest's second: its sizes are not that level's
    bad = l;
    bad.first_level = 1;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_GUEST);
    bad = l;
    bad.width = bad.height = 2048;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_SIZE);
    // a P8: its TLUT's entries and offset
    p8_texture(&g, &t, TEX_AT, PALETTE_AT, 64, 1);
    ASSERT(wl_nv2a_texture_layout(&t, false, &l));
    ASSERT_EQ(0u, wl_nv2a_texverify_layout_faults(&t, &l, image));
    bad = l;
    bad.tlut_entries = 100;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_TLUT);
    bad = l;
    bad.tlut_offset += 2;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_OFFSETS);
    bad = l;
    bad.tlut_offset = 0; // (over the image)
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_OFFSETS);
    // a DXT5: its I4 alpha's bytes
    memset(&t, 0, sizeof t);
    t.color = WL_NV2A_TEX_L_DXT45;
    t.known = 1;
    t.compressed = 1;
    t.width = t.height = 16;
    t.depth = 1;
    t.levels = 1;
    t.total_bytes = t.face_bytes = 256;
    ASSERT(wl_nv2a_texture_layout(&t, false, &l));
    ASSERT_EQ(0u, wl_nv2a_texverify_layout_faults(&t, &l, image));
    bad = l;
    bad.alpha_bytes += 32;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_BYTES);
    bad = l;
    bad.format = WL_GXC_RGB565;
    ASSERT(wl_nv2a_texverify_layout_faults(&t, &bad, image) & WL_NV2A_TEXVERIFY_L_FORMAT);
    free(g.ram);
    PASS();
}

TEST layout_fault_counted_at_conversion(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture t;
    WlNv2aTexEntry copy;
    WlNv2aTexVerifyStats s;
    const WlNv2aTexEntry *e;
    bool made;

    ASSERT(t_create(&g, NULL) != NULL);
    wl_nv2a_texverify_set_mode(WL_NV2A_TEXVERIFY_SAMPLED);
    cache_init(&cache);
    argb_texture(&g, &t, 16, 5);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, true, &made);
    ASSERT(e != NULL && made);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(1u, s.layouts);
    ASSERT_EQ(0u, s.layout_faults);
    copy = *e;
    copy.layout.image_bytes += 64u; // (a level's offset GX would not read it at)
    wl_nv2a_texverify_made(&t, &copy);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(2u, s.layouts);
    ASSERT_EQ(1u, s.layout_faults);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

TEST reconversion_finds_a_changed_image_and_a_stale_hit(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture t;
    WlNv2aTexVerifyStats s;
    const WlNv2aTexEntry *e;
    uint8_t *image;
    bool made;

    ASSERT(t_create(&g, NULL) != NULL);
    wl_nv2a_texverify_set_mode(WL_NV2A_TEXVERIFY_ARMED);
    cache_init(&cache);
    argb_texture(&g, &t, 32, 6);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, true, &made);
    ASSERT(e != NULL && made);
    // as made: the same bytes
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &t, e, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(1u, s.samples);
    ASSERT_EQ(0u, s.mismatches);
    // once a frame
    wl_nv2a_texverify_bind(&cache, g.dev, 1, &t, e, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(1u, s.samples);
    // a byte of level 2 of the image changed behind the cache (another writer): a mismatch, the
    // guest's bytes as they were
    image = (uint8_t *)e->image;
    image[wl_gxc_tex_bytes(WL_GXC_RGBA8, 32, 32) + wl_gxc_tex_bytes(WL_GXC_RGBA8, 16, 16) + 5] ^=
        0x40u;
    wl_nv2a_texverify_frame(&cache);
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &t, e, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(2u, s.samples);
    ASSERT_EQ(1u, s.mismatches);
    ASSERT_EQ(0u, s.stale_hits);
    image[wl_gxc_tex_bytes(WL_GXC_RGBA8, 32, 32) + wl_gxc_tex_bytes(WL_GXC_RGBA8, 16, 16) + 5] ^=
        0x40u;
    // the guest's texel rewritten, the cache not asked again in its frame: its image is a stale hit
    g.ram[TEX_AT + 9] ^= 0xFFu;
    ASSERT(wl_nv2a_texcache_get(&cache, g.dev, &t, true, &made) == e);
    ASSERT_FALSE(made);
    wl_nv2a_texverify_frame(&cache);
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &t, e, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(3u, s.samples);
    ASSERT_EQ(2u, s.mismatches);
    ASSERT_EQ(1u, s.stale_hits);
    // the cache's next frame makes it again: no fault
    wl_nv2a_texcache_frame_done(&cache);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, true, &made);
    ASSERT(e != NULL && made);
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &t, e, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(4u, s.samples);
    ASSERT_EQ(2u, s.mismatches);
    // not the cache's image (a stand-in): counted apart, not converted
    {
        WlNv2aTexEntry other = *e;
        wl_nv2a_texverify_frame(&cache);
        wl_nv2a_texverify_bind(&cache, g.dev, 0, &t, &other, 0);
        wl_nv2a_texverify_stats(&s);
        ASSERT_EQ(4u, s.samples);
        ASSERT_EQ(1u, s.standins);
    }
    wl_nv2a_texverify_summary(&cache);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

TEST sampled_mode_converts_one_each_eight_frames(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture t;
    WlNv2aTexVerifyStats s;
    const WlNv2aTexEntry *e;
    unsigned f, b;
    bool made;

    ASSERT(t_create(&g, NULL) != NULL);
    wl_nv2a_texverify_set_mode(WL_NV2A_TEXVERIFY_SAMPLED);
    cache_init(&cache);
    argb_texture(&g, &t, 16, 1);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL);
    for (f = 0; f < 256; f++) {
        for (b = 0; b < 4; b++) {
            wl_nv2a_texverify_bind(&cache, g.dev, b, &t, e, 0);
        }
        wl_nv2a_texverify_frame(&cache);
    }
    wl_nv2a_texverify_stats(&s);
    // (one due each 8 frames, up to 15 binds passed over first: at 4 binds a frame most are done in
    // the frame due)
    ASSERT(s.samples >= 24u && s.samples <= 32u);
    ASSERT_EQ(0u, s.mismatches);
    // off: nothing
    wl_nv2a_texverify_set_mode(WL_NV2A_TEXVERIFY_OFF);
    for (f = 0; f < 16; f++) {
        wl_nv2a_texverify_bind(&cache, g.dev, 0, &t, e, 0);
        wl_nv2a_texverify_frame(&cache);
    }
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(0u, s.samples);
    ASSERT_EQ(0u, s.frames);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

TEST tlut_contents_and_slots(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture a, b;
    WlNv2aTexVerifyStats s;
    const WlNv2aTexEntry *ea, *eb, *entries[4] = {NULL, NULL, NULL, NULL};
    uint8_t *table;
    bool made;

    ASSERT(t_create(&g, NULL) != NULL);
    wl_nv2a_texverify_set_mode(WL_NV2A_TEXVERIFY_SAMPLED);
    cache_init(&cache);
    p8_texture(&g, &a, TEX_AT, PALETTE_AT, 256, 1);
    p8_texture(&g, &b, TEX_AT + 0x1000u, PALETTE_AT + 0x1000u, 64, 2);
    ea = wl_nv2a_texcache_get(&cache, g.dev, &a, false, &made);
    eb = wl_nv2a_texcache_get(&cache, g.dev, &b, false, &made);
    ASSERT(ea != NULL && eb != NULL);
    ASSERT_EQ(WL_GXC_C8, ea->layout.format);
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &a, ea, 0);
    wl_nv2a_texverify_bind(&cache, g.dev, 1, &b, eb, 1);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(2u, s.tlut_checks);
    ASSERT_EQ(0u, s.tlut_mismatches);
    ASSERT_EQ(1u, s.tlut_short); // (64 entries: GX loads 256)
    // slots 0 and 1: apart
    entries[0] = ea;
    entries[1] = eb;
    wl_nv2a_texverify_draw(entries, 4);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(0u, s.tlut_clashes);
    // one slot given both palettes, then slots 0 and 8 (one region under layout C: slot n's memory
    // is n % 8's)
    wl_nv2a_texverify_bind(&cache, g.dev, 1, &b, eb, 0);
    wl_nv2a_texverify_draw(entries, 4);
    wl_nv2a_texverify_bind(&cache, g.dev, 1, &b, eb, 8);
    wl_nv2a_texverify_draw(entries, 4);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(2u, s.tlut_clashes);
    // an entry of the TLUT GX loads changed behind the cache: found at its next frame's first bind
    table = (uint8_t *)ea->image + ea->layout.tlut_offset;
    table[2 * 77] ^= 0x10u;
    wl_nv2a_texverify_frame(&cache);
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &a, ea, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(3u, s.tlut_checks);
    ASSERT_EQ(1u, s.tlut_mismatches);
    table[2 * 77] ^= 0x10u;
    // the guest's palette changed, the cache not asked again: the same
    g.ram[PALETTE_AT + 4 * 3] ^= 0xF0u;
    wl_nv2a_texverify_frame(&cache);
    wl_nv2a_texverify_bind(&cache, g.dev, 0, &a, ea, 0);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(2u, s.tlut_mismatches);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

TEST tmem_written_without_its_invalidate(void) {
    static WlNv2aTexCache cache;
    TGuest g;
    WlNv2aTexture t;
    WlNv2aTexVerifyStats s;
    const WlNv2aTexEntry *e, *entries[4] = {NULL, NULL, NULL, NULL};
    bool made;

    ASSERT(t_create(&g, NULL) != NULL);
    wl_nv2a_texverify_set_mode(WL_NV2A_TEXVERIFY_SAMPLED);
    cache_init(&cache);
    argb_texture(&g, &t, 16, 1);
    e = wl_nv2a_texcache_get(&cache, g.dev, &t, false, &made);
    ASSERT(e != NULL);
    entries[2] = e;
    // made (flushed), invalidated, drawn: in order
    wl_nv2a_texverify_written(e->image, e->layout.total_bytes);
    wl_gx_direct_texture_invalidate();
    wl_nv2a_texverify_draw(entries, 4);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(0u, s.tmem_stale);
    // rewritten in place (part of it) and drawn without an invalidate: GX's cache may hold its old
    // lines
    wl_nv2a_texverify_written((const uint8_t *)e->image + 64, 32);
    wl_nv2a_texverify_draw(entries, 4);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(1u, s.tmem_stale);
    // other memory written: not this draw's
    wl_gx_direct_texture_invalidate();
    {
        static uint8_t elsewhere[64] __attribute__((aligned(32)));
        wl_nv2a_texverify_written(elsewhere, sizeof elsewhere);
    }
    wl_nv2a_texverify_draw(entries, 4);
    wl_nv2a_texverify_stats(&s);
    ASSERT_EQ(1u, s.tmem_stale);
    ASSERT_EQ(3u, s.written);
    ASSERT_EQ(3u, s.draws);
    wl_nv2a_texcache_clear(&cache);
    t_destroy(&g);
    PASS();
}

SUITE(texverify_suite) {
    RUN_TEST(layouts_against_gx_rules);
    RUN_TEST(layout_fault_counted_at_conversion);
    RUN_TEST(reconversion_finds_a_changed_image_and_a_stale_hit);
    RUN_TEST(sampled_mode_converts_one_each_eight_frames);
    RUN_TEST(tlut_contents_and_slots);
    RUN_TEST(tmem_written_without_its_invalidate);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(texverify_suite);
    GREATEST_MAIN_END();
}
