// SPDX-License-Identifier: MIT
// The lockstep compare (lockstep.h) on synthetic guest memory: the settings' text; a page's digest the
// same on any host (a fixed value, checked on the little-endian host and the big-endian ppc-be build);
// the points' lines (the regions a store changed, nothing when nothing did, a region's digest back to
// what it was when its bytes are); the window's page lines and a dump's bytes; the watch's changes at
// the safe point; the GPU's digest the same however the words come. Built twice: without paging, and
// under a frame limit with a swap file (WL_XBRT_LOCKSTEP_PAGED), where the write watch decides what is
// hashed again and pages come back from the swap file to be hashed.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/crash.h"
#include "xbox/runtime/lockstep.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/mmio.h"

#define PAGE WL_XB_PAGE
#define RAM_MB 16u
#define FRAMES 96u

static bool g_up;
static char g_dir[256];

// the lockstep lines logged
#define LINES 4096
static char *g_lines[LINES];
static int g_nlines;

static void sink(void *user, WlLogLevel level, const char *tag, const char *line) {
    (void)user;
    (void)level;
    if (strcmp(tag, "lockstep") == 0 && g_nlines < LINES) {
        g_lines[g_nlines++] = strdup(line);
    }
}

static void lines_clear(void) {
    for (int i = 0; i < g_nlines; i++) {
        free(g_lines[i]);
    }
    g_nlines = 0;
}

// the first line since the last clear that begins with `prefix` (NULL: none)
static const char *line_with(const char *prefix) {
    for (int i = 0; i < g_nlines; i++) {
        if (strncmp(g_lines[i], prefix, strlen(prefix)) == 0) {
            return g_lines[i];
        }
    }
    return NULL;
}

// a field "key=value" of a line (hex or decimal by `base`)
static uint64_t field(const char *line, const char *key, int base) {
    char k[32];
    snprintf(k, sizeof k, " %s=", key);
    const char *at = line != NULL ? strstr(line, k) : NULL;
    return at != NULL ? strtoull(at + strlen(k), NULL, base) : UINT64_MAX;
}

// the digest a region line gives region `r` (UINT32_MAX: not there)
static uint32_t region_in(uint32_t point, uint32_t r) {
    char head[32], item[24];
    snprintf(head, sizeof head, "p=%u r ", (unsigned)point);
    snprintf(item, sizeof item, " %x=", (unsigned)r);
    for (int i = 0; i < g_nlines; i++) {
        if (strncmp(g_lines[i], head, strlen(head)) == 0) {
            const char *at = strstr(g_lines[i] + strlen(head) - 1u, item);
            if (at != NULL) {
                return (uint32_t)strtoul(at + strlen(item), NULL, 16);
            }
        }
    }
    return UINT32_MAX;
}

static void up(void) {
    if (g_up) {
        return;
    }
    wl_log_set_sink(sink, NULL);
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wl_xbrt_lockstep_XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        return;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
    WlXbMemConfig cfg;
    wl_xb_mem_config_default(&cfg);
    cfg.ram_bytes = RAM_MB << 20;
#if defined(WL_XBRT_LOCKSTEP_PAGED)
    cfg.frame_limit_bytes = FRAMES * PAGE;
    cfg.swap_path = "sd:/pagefile.sys";
#endif
    if (wl_xb_mem_init(&cfg) == WL_OK && wl_xb_fault_install() == WL_OK) {
        g_up = true;
    }
}

TEST parse_settings(void) {
    WlXbLockstepConfig c;
    char why[128];
    ASSERT_EQ(WL_OK, wl_xb_lockstep_parse("", &c, why, sizeof why));
    ASSERT_EQ(30u, c.every);
    ASSERT(c.to < c.from); // (no window)
    ASSERT_EQ(0u, c.watch_bytes);
    ASSERT_EQ(WL_OK, wl_xb_lockstep_parse("# a comment\nevery=10 from=200 to=230\n pages=10000-20000,0x3f000-40000 "
                                          "dump=210,220 watch=80123456:16 max=50 nogpu",
                                          &c, why, sizeof why));
    ASSERT_EQ(10u, c.every);
    ASSERT_EQ(200u, c.from);
    ASSERT_EQ(230u, c.to);
    ASSERT_EQ(2u, c.range_n);
    ASSERT_EQ_FMT(0x10000u, c.range_lo[0], "%x");
    ASSERT_EQ_FMT(0x20000u, c.range_hi[0], "%x");
    ASSERT_EQ_FMT(0x3F000u, c.range_lo[1], "%x");
    ASSERT_EQ(2u, c.dump_n);
    ASSERT_EQ(220u, c.dump_frame[1]);
    ASSERT_EQ_FMT(0x80123456u, c.watch_va, "%x");
    ASSERT_EQ(16u, c.watch_bytes);
    ASSERT_EQ(50u, c.watch_max);
    ASSERT(c.no_gpu);
    ASSERT_EQ(WL_ERR_ARG, wl_xb_lockstep_parse("every=0", &c, why, sizeof why));
    ASSERT_EQ(WL_ERR_ARG, wl_xb_lockstep_parse("watch=1000:65", &c, why, sizeof why));
    ASSERT_EQ(WL_ERR_ARG, wl_xb_lockstep_parse("pages=2000-1000", &c, why, sizeof why));
    ASSERT_EQ(WL_ERR_ARG, wl_xb_lockstep_parse("evry=3", &c, why, sizeof why));
    ASSERT(strstr(why, "evry=3") != NULL);
    PASS();
}

// The digest reads little-endian words: the same value on the host and on ppc-be.
TEST page_hash_is_portable(void) {
    static uint8_t page[PAGE];
    for (uint32_t i = 0; i < PAGE; i++) {
        page[i] = (uint8_t)(i * 7u + (i >> 8));
    }
    ASSERT_EQ_FMT(0x9339AC27u, wl_xb_lockstep_page_hash(page), "%08x");
    // one byte anywhere changes it; the same change in two places 512 bytes apart too
    uint32_t h0 = wl_xb_lockstep_page_hash(page);
    page[100] ^= 1;
    ASSERT(wl_xb_lockstep_page_hash(page) != h0);
    page[612] ^= 1;
    ASSERT(wl_xb_lockstep_page_hash(page) != h0);
    page[100] ^= 1;
    page[612] ^= 1;
    ASSERT_EQ(h0, wl_xb_lockstep_page_hash(page));
    PASS();
}


static WlResult begin_text(const char *text) {
    WlXbLockstepConfig c;
    char why[128];
    wl_xb_lockstep_stop();
    if (wl_xb_lockstep_parse(text, &c, why, sizeof why) != WL_OK) {
        return WL_ERR_ARG;
    }
    return wl_xb_lockstep_begin(&c, "sd:", "sd:"); // (the dumps, lockstep.next: the test's folder)
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// By default the default NaN's two signs hash alike (a float's 0x7FC00000 / 0xFFC00000, a double's high
// word 0x7FF80000 / 0xFFF80000: the Wii's and x86's); every other word counts, and with nanexact they too.
TEST page_hash_folds_the_nan_sign(void) {
    up();
    ASSERT(g_up);
    static uint8_t a[PAGE], b[PAGE];
    memset(a, 0x11, sizeof a);
    memset(b, 0x11, sizeof b);
    put_le32(a + 40, 0x7FC00000u);
    put_le32(b + 40, 0xFFC00000u);
    put_le32(a + 1004, 0x7FF80000u); // (a double's high word)
    put_le32(b + 1004, 0xFFF80000u);
    put_le32(a + 1000, 0u);
    put_le32(b + 1000, 0u);
    lines_clear();
    ASSERT_EQ(WL_OK, begin_text("every=30"));
    ASSERT(line_with("v1 ") != NULL && strstr(line_with("v1 "), " nan=fold") != NULL);
    ASSERT_EQ(wl_xb_lockstep_page_hash(a), wl_xb_lockstep_page_hash(b));
    ASSERT_EQ_FMT(0xFFC00000u, wl_xb_lockstep_nan_fold(0x7FC00000u), "%08x");
    ASSERT_EQ_FMT(0xFFF80000u, wl_xb_lockstep_nan_fold(0x7FF80000u), "%08x");
    ASSERT_EQ_FMT(0x7FC00001u, wl_xb_lockstep_nan_fold(0x7FC00001u), "%08x"); // another NaN: as it is
    ASSERT_EQ_FMT(0x3F800000u, wl_xb_lockstep_nan_fold(0x3F800000u), "%08x");
    put_le32(b + 2000, 0xFFC00001u); // a NaN with a payload: counts
    put_le32(a + 2000, 0x7FC00001u);
    ASSERT(wl_xb_lockstep_page_hash(a) != wl_xb_lockstep_page_hash(b));
    put_le32(b + 2000, 0x11111111u);
    put_le32(a + 2000, 0x11111111u);
    lines_clear();
    ASSERT_EQ(WL_OK, begin_text("every=30 nanexact"));
    ASSERT(line_with("v1 ") != NULL && strstr(line_with("v1 "), " nan=exact") != NULL);
    ASSERT(wl_xb_lockstep_page_hash(a) != wl_xb_lockstep_page_hash(b));
    ASSERT_EQ(WL_OK, begin_text("every=30")); // (the default again for the tests after)
    wl_xb_lockstep_stop();
    PASS();
}

// the GPU's field of point `p`'s line
static void gpu_of(uint32_t p, char *out, size_t cap) {
    char head[16];
    snprintf(head, sizeof head, "p=%u ", (unsigned)p);
    const char *l = line_with(head);
    const char *g = l != NULL ? strstr(l, "gpu=") : NULL;
    out[0] = '\0';
    if (g != NULL) {
        size_t n = strcspn(g + 4, " ");
        snprintf(out, cap, "%.*s", (int)n, g + 4);
    }
}

// The GPU's digest runs over the words in order: the same however the pusher's spans cut them; each
// flip is said with the words and the digest so far.
TEST gpu_digest_ignores_spans(void) {
    up();
    ASSERT(g_up);
    static uint8_t words[4096];
    for (uint32_t i = 0; i < sizeof words; i++) {
        words[i] = (uint8_t)(i * 13u + (i >> 9));
    }
    char a[64], b[64];
    ASSERT_EQ(WL_OK, begin_text("every=1"));
    lines_clear();
    wl_xb_lockstep_gpu_words(NULL, words, sizeof words, 0);
    wl_xb_lockstep_frame(1);
    gpu_of(0, a, sizeof a);
    ASSERT_EQ(WL_OK, begin_text("every=1"));
    lines_clear();
    wl_xb_lockstep_gpu_words(NULL, words, 12, 0);
    wl_xb_lockstep_gpu_words(NULL, words + 12, 1000, 0);
    wl_xb_lockstep_gpu_words(NULL, words + 1012, sizeof words - 1012, 1); // (a flip in the last span)
    wl_xb_lockstep_frame(1);
    gpu_of(0, b, sizeof b);
    ASSERT(a[0] != '\0');
    // the same words and digest; the flips differ (1 here)
    ASSERT_STR_EQ(strchr(a, ','), strchr(b, ','));
    ASSERT_EQ('1', b[0]);
    const char *g = line_with("p=0 g ");
    ASSERT(g != NULL);
    char want[48];
    snprintf(want, sizeof want, " 1:1024:%s", strrchr(b, ',') + 1);
    ASSERT(strstr(g, want) != NULL);
    // a word changed: another digest
    words[2000] ^= 0x80;
    ASSERT_EQ(WL_OK, begin_text("every=1"));
    lines_clear();
    wl_xb_lockstep_gpu_words(NULL, words, sizeof words, 0);
    wl_xb_lockstep_frame(1);
    gpu_of(0, b, sizeof b);
    ASSERT(strcmp(a, b) != 0);
    wl_xb_lockstep_stop();
    PASS();
}

static uint32_t user_va(uint32_t pages) {
    uint32_t va = 0;
    if (wl_xb_va_alloc(&va, pages * PAGE, 0x00400000u, WL_XB_PROT_READWRITE) != WL_OK) {
        return 0;
    }
    return va;
}

static uint32_t g_va; // the buffer of the tests below: 2 * FRAMES pages

static void fill_buffer(void) {
    if (g_va == 0) {
        g_va = user_va(2u * FRAMES);
        for (uint32_t i = 0; g_va != 0 && i < 2u * FRAMES * PAGE; i += 4u) {
            wl_xb_wr32(g_va + i, i * 2654435761u);
        }
    }
}

#if defined(WL_XBRT_LOCKSTEP_PAGED)
// The buffer's page `keep` out to the swap file: the others stored with their own words, over and over
// (dirty pages: the clock takes the clean ones first). Whether it went.
static bool push_out(uint32_t va, uint32_t n, uint32_t keep) {
    for (uint32_t k = 0; k < 4u && wl_xb_mem_resident(va + keep * PAGE); k++) {
        for (uint32_t i = 0; i < n; i++) {
            if (i != keep) {
                wl_xb_wr32(va + i * PAGE, wl_xb_rd32(va + i * PAGE));
            }
        }
    }
    return !wl_xb_mem_resident(va + keep * PAGE);
}
#endif

TEST points_name_the_changed_regions(void) {
    up();
    ASSERT(g_up);
    fill_buffer(); // (paged: most of it in the swap file at the first point)
    ASSERT(g_va != 0);
    const uint32_t va = g_va, n = 2u * FRAMES;
    uint32_t phys = 0;
    ASSERT(wl_xb_va_to_phys(va + 5u * PAGE, &phys));
    const uint32_t r5 = phys >> WL_XB_LOCKSTEP_REGION_SHIFT;
    ASSERT_EQ(WL_OK, begin_text("every=10"));
    lines_clear();
    wl_xb_lockstep_frame(9); // (not a point)
    ASSERT(line_with("p=") == NULL);
    wl_xb_lockstep_frame(10);
    const char *p0 = line_with("p=0 f=10 ");
    ASSERT(p0 != NULL);
    ASSERT_EQ((RAM_MB << 20) >> WL_XB_LOCKSTEP_REGION_SHIFT, field(p0, "n", 10)); // (the first: every region)
    uint64_t all0 = field(p0, "all", 16);
    uint32_t before = region_in(0, r5);
    ASSERT(before != UINT32_MAX);
    // nothing written: nothing changed (and, paged, nothing hashed again)
    lines_clear();
    wl_xb_lockstep_frame(20);
    const char *p1 = line_with("p=1 ");
    ASSERT(p1 != NULL);
    ASSERT_EQ(0u, field(p1, "n", 10));
    ASSERT_EQ(all0, field(p1, "all", 16));
#if defined(WL_XBRT_LOCKSTEP_PAGED)
    ASSERT_EQ(0u, field(p1, "hashed", 10));
#endif
    // one word: its region and no other
    uint32_t old = wl_xb_rd32(va + 5u * PAGE + 64u);
    wl_xb_wr32(va + 5u * PAGE + 64u, old ^ 0x10u);
    lines_clear();
    wl_xb_lockstep_frame(30);
    const char *p2 = line_with("p=2 ");
    ASSERT(p2 != NULL);
    ASSERT_EQ(1u, field(p2, "n", 10));
    ASSERT_EQ(1u, field(p2, "pages", 10));
    uint32_t after = region_in(2, r5);
    ASSERT(after != UINT32_MAX && after != before);
    ASSERT(field(p2, "all", 16) != all0);
#if defined(WL_XBRT_LOCKSTEP_PAGED)
    ASSERT_EQ(1u, field(p2, "hashed", 10));
    // the page out to the swap file before its bytes are put back
    ASSERT(push_out(va, n, 5u));
#else
    (void)n;
#endif
    wl_xb_wr32(va + 5u * PAGE + 64u, old);
#if defined(WL_XBRT_LOCKSTEP_PAGED)
    // and out again, so the point reads it back from the swap file to hash it
    ASSERT(push_out(va, n, 5u));
#endif
    lines_clear();
    wl_xb_lockstep_frame(40);
    ASSERT_EQ(before, region_in(3, r5));
    ASSERT_EQ(all0, field(line_with("p=3 "), "all", 16));
    // a fresh compare over the same bytes: the same digests from scratch
    ASSERT_EQ(WL_OK, begin_text("every=10"));
    lines_clear();
    wl_xb_lockstep_frame(50);
    ASSERT_EQ(all0, field(line_with("p=0 "), "all", 16));
    ASSERT_EQ(before, region_in(0, r5));
    wl_xb_lockstep_stop();
    PASS();
}

// A page written in two intervals running: the second interval's stores are seen too (the host's write watch
// left a page its look found written open for writing, and the next interval's stores went unseen; `verify`
// found it in a title run: 106596 pages missed over 1090 points).
TEST stores_in_each_interval_are_seen(void) {
    up();
    ASSERT(g_up);
    fill_buffer();
    ASSERT(g_va != 0);
    const uint32_t va = g_va + 11u * PAGE;
    ASSERT_EQ(WL_OK, begin_text("every=1 verify"));
    lines_clear();
    wl_xb_lockstep_frame(1);
    for (uint32_t k = 0; k < 4u; k++) {
        wl_xb_wr32(va + 8u * k, 0x5150A000u + k);
        wl_xb_lockstep_frame(2u + k);
        char head[16];
        snprintf(head, sizeof head, "p=%u ", (unsigned)(1u + k));
        const char *p = line_with(head);
        ASSERT(p != NULL);
        ASSERT_EQ(1u, field(p, "pages", 10));
        ASSERT_EQ(0u, field(p, "missed", 10));
    }
    ASSERT(line_with("verify: page") == NULL);
    wl_xb_lockstep_stop();
    PASS();
}

// The window: a point at each of its frames with the pages that changed, a dump of `pages`, and the
// watch's changes at the safe point.
TEST window_pages_dump_and_watch(void) {
    up();
    ASSERT(g_up);
    fill_buffer();
    ASSERT(g_va != 0);
    const uint32_t va = g_va;
    uint32_t phys = 0, phys9 = 0;
    ASSERT(wl_xb_va_to_phys(va + 7u * PAGE, &phys));
    ASSERT(wl_xb_va_to_phys(va + 9u * PAGE, &phys9));
    char text[256];
    snprintf(text, sizeof text, "every=100 from=11 to=13 pages=%x-%x dump=12 watch=%x:8 max=2", (unsigned)phys,
             (unsigned)(phys + PAGE), (unsigned)(va + 7u * PAGE + 32u));
    ASSERT_EQ(WL_OK, begin_text(text));
    lines_clear();
    wl_xb_lockstep_frame(10); // (not a point, not the window)
    ASSERT(line_with("p=") == NULL);
    wl_xb_lockstep_frame(11); // the window: a point, the watch on
    ASSERT(line_with("p=0 f=11 ") != NULL);
    const char *on = line_with("watch on f=11 ");
    ASSERT(on != NULL);
    ASSERT_EQ_FMT(phys + 32u, (uint32_t)field(on, "phys", 16), "%x");
    ASSERT(line_with("base ") != NULL);
    // nothing changed: the safe point says nothing
    lines_clear();
    wl_xb_lockstep_safe_point();
    ASSERT(line_with("w ") == NULL);
    // a store to the watched bytes: one change, its bytes (little-endian) and where from
    wl_xb_wr32(va + 7u * PAGE + 36u, 0xA1B2C3D4u);
    wl_xb_lockstep_safe_point();
    wl_xb_lockstep_safe_point();
    const char *w = line_with("w 0 f=11 ");
    ASSERT(w != NULL);
    ASSERT(strstr(w, "d4c3b2a1 from") != NULL);
    ASSERT(strstr(w, " th=") != NULL);
    // two more: the second still logged, the third counted only (max=2)
    wl_xb_wr32(va + 7u * PAGE + 32u, 1u);
    wl_xb_lockstep_safe_point();
    wl_xb_wr32(va + 7u * PAGE + 32u, 2u);
    wl_xb_lockstep_safe_point();
    ASSERT(line_with("w 1 ") != NULL);
    ASSERT(line_with("w 2 ") == NULL);
    // the next frame: its pages listed (of `pages` only: page 9 changed too but is outside them)
    wl_xb_wr32(va + 9u * PAGE, 77u);
    lines_clear();
    wl_xb_lockstep_frame(12);
    const char *p1 = line_with("p=1 f=12 ");
    ASSERT(p1 != NULL);
    ASSERT(strstr(p1, " window") != NULL);
    ASSERT_EQ(2u, field(p1, "pages", 10));
    const char *pg = line_with("p=1 pg ");
    ASSERT(pg != NULL);
    char item[16];
    snprintf(item, sizeof item, " %x=", (unsigned)(phys >> 12));
    ASSERT(strstr(pg, item) != NULL);
    snprintf(item, sizeof item, " %x=", (unsigned)(phys9 >> 12));
    ASSERT(strstr(pg, item) == NULL);
    // the dump at frame 12: the page's bytes
    const char *d = line_with("dump f=12 ");
    ASSERT(d != NULL);
    char path[320];
    snprintf(path, sizeof path, "%s/lockstep_f12.bin", g_dir);
    FILE *f = fopen(path, "rb");
    ASSERT(f != NULL);
    static uint8_t got[PAGE];
    size_t n = fread(got, 1, sizeof got, f);
    fclose(f);
    ASSERT_EQ((size_t)PAGE, n);
    ASSERT_EQ(2u, (uint32_t)got[32] | (uint32_t)got[33] << 8);
    ASSERT_EQ(0xA1u, got[39]);
    // past the window: the watch off with its count, points only every 100 frames again
    lines_clear();
    wl_xb_lockstep_frame(13);
    ASSERT(line_with("p=2 f=13 ") != NULL);
    wl_xb_lockstep_frame(14);
    const char *off = line_with("watch off f=14");
    ASSERT(off != NULL);
    ASSERT(strstr(off, "3 changes, 2 logged") != NULL);
    ASSERT_EQ(0u, g_wl_xb_lockstep_watching);
    ASSERT(line_with("p=3 ") == NULL);
    wl_xb_lockstep_frame(100);
    ASSERT(line_with("p=3 f=100 ") != NULL);
    wl_xb_lockstep_stop();
    PASS();
}

// a point's line's field as text (the token after "key=")
static void token_of(const char *line, const char *key, char *out, size_t cap) {
    char k[32];
    snprintf(k, sizeof k, " %s=", key);
    const char *at = line != NULL ? strstr(line, k) : NULL;
    out[0] = '\0';
    if (at != NULL) {
        at += strlen(k);
        snprintf(out, cap, "%.*s", (int)strcspn(at, " "), at);
    }
}

// The compare with the host's points as the run goes: a reference made from one run (its times "-": outside the
// deterministic mode the clock is the host's), a second run that parts from it at frame 20, named there, its regions
// dumped and the next run's window written; then `next` takes that window.
TEST ref_and_next(void) {
    up();
    ASSERT(g_up);
    fill_buffer();
    ASSERT(g_va != 0);
    const uint32_t va = g_va;
    uint32_t phys = 0;
    ASSERT(wl_xb_va_to_phys(va + 3u * PAGE, &phys));
    const uint32_t r3 = phys >> WL_XB_LOCKSTEP_REGION_SHIFT;
    const uint32_t old = wl_xb_rd32(va + 3u * PAGE);
    // the "host": points at 10, 20 (a store between) and 30
    ASSERT_EQ(WL_OK, begin_text("every=10"));
    lines_clear();
    wl_xb_lockstep_frame(10);
    wl_xb_wr32(va + 3u * PAGE, 0x11111111u);
    wl_xb_lockstep_frame(20);
    wl_xb_lockstep_frame(30);
    char ref[8192];
    size_t n = (size_t)snprintf(ref, sizeof ref, "LSREF 1 every=10\n");
    for (uint32_t p = 0; p < 3u; p++) {
        char head[16], all[16], gpu[48];
        snprintf(head, sizeof head, "p=%u ", (unsigned)p);
        const char *l = line_with(head);
        ASSERT(l != NULL);
        token_of(l, "all", all, sizeof all);
        token_of(l, "gpu", gpu, sizeof gpu);
        n += (size_t)snprintf(ref + n, sizeof ref - n, "P %u - %s %s\n", (unsigned)(p + 1u) * 10u, all, gpu);
        snprintf(head, sizeof head, "p=%u r ", (unsigned)p);
        for (int i = 0; i < g_nlines && n < sizeof ref - 512u; i++) {
            if (strncmp(g_lines[i], head, strlen(head)) == 0) {
                n += (size_t)snprintf(ref + n, sizeof ref - n, "%s\n", g_lines[i] + strlen(head));
            }
        }
    }
    char path[320];
    snprintf(path, sizeof path, "%s/ref.txt", g_dir);
    FILE *f = fopen(path, "w");
    ASSERT(f != NULL);
    fputs(ref, f);
    fclose(f);
    // the "console": the same until the store, which puts another value
    wl_xb_wr32(va + 3u * PAGE, old);
    ASSERT_EQ(WL_OK, begin_text("every=10 ref=ref.txt"));
    lines_clear();
    wl_xb_lockstep_frame(10);
    ASSERT(line_with("ref: FIRST") == NULL);
    wl_xb_wr32(va + 3u * PAGE, 0x22222222u);
    wl_xb_lockstep_frame(20);
    const char *d = line_with("ref: FIRST DIFFERENCE at frame 20 (the host's game agreed at 1 points, the last at frame 10)");
    ASSERT(d != NULL);
    char item[16];
    snprintf(item, sizeof item, " %x ", (unsigned)r3);
    const char *regs = line_with("ref: p=1 regions differing:");
    ASSERT(regs != NULL && strstr(regs, item) != NULL && strstr(regs, "(1)") != NULL);
    char want[96];
    snprintf(want, sizeof want, "every=10 from=10 to=20 pages=%x-%x dump=20", (unsigned)(r3 << 16), (unsigned)((r3 + 1u) << 16));
    snprintf(path, sizeof path, "%s/lockstep.next", g_dir);
    char next[128] = "";
    f = fopen(path, "r");
    ASSERT(f != NULL);
    ASSERT(fgets(next, sizeof next, f) != NULL);
    fclose(f);
    ASSERT_STR_EQ(want, strtok(next, "\n"));
    ASSERT(line_with("dump f=20 ") != NULL);
    // nothing more said at the next point (the first difference only)
    lines_clear();
    wl_xb_lockstep_frame(30);
    ASSERT(line_with("ref: ") == NULL);
    // `next`: that window, with this run's own words after it
    wl_xb_lockstep_stop();
    setenv("WL_XB_LOCKSTEP", "next max=7", 1);
    lines_clear();
    wl_xb_lockstep_start("sd:", "sd:");
    unsetenv("WL_XB_LOCKSTEP");
    ASSERT(wl_xb_lockstep_active());
    const char *v1 = line_with("v1 ");
    ASSERT(v1 != NULL);
    ASSERT(strstr(v1, " from=10 to=20 ") != NULL);
    ASSERT(strstr(v1, " dump=20 ") != NULL);
    ASSERT(strstr(v1, " max=7 ") != NULL);
    wl_xb_lockstep_stop();
    wl_xb_wr32(va + 3u * PAGE, old);
    unlink(path);
    // `next` with no lockstep.next (the run before agreed with the host): this run's own words
    setenv("WL_XB_LOCKSTEP", "next every=5 max=9", 1);
    lines_clear();
    wl_xb_lockstep_start("sd:", "sd:");
    unsetenv("WL_XB_LOCKSTEP");
    ASSERT(wl_xb_lockstep_active());
    v1 = line_with("v1 ");
    ASSERT(v1 != NULL && strstr(v1, " every=5 ") != NULL && strstr(v1, " max=9 ") != NULL);
    ASSERT(line_with("next: no ") != NULL);
    wl_xb_lockstep_stop();
    snprintf(path, sizeof path, "%s/ref.txt", g_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/lockstep_f20.bin", g_dir);
    unlink(path);
    PASS();
}

SUITE(lockstep) {
    RUN_TEST(parse_settings);
    RUN_TEST(page_hash_is_portable);
    RUN_TEST(page_hash_folds_the_nan_sign);
    RUN_TEST(gpu_digest_ignores_spans);
    RUN_TEST(points_name_the_changed_regions);
    RUN_TEST(stores_in_each_interval_are_seen);
    RUN_TEST(window_pages_dump_and_watch);
    RUN_TEST(ref_and_next);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(lockstep);
    lines_clear();
    char path[300];
    snprintf(path, sizeof path, "%s/pagefile.sys", g_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/lockstep_f12.bin", g_dir);
    unlink(path);
    rmdir(g_dir);
    GREATEST_MAIN_END();
}
