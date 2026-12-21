// SPDX-License-Identifier: MIT
// The lockstep compare (lockstep.h): digests of guest RAM by page and region at the harness's frames,
// a running digest of the pusher's words, a watch of a few bytes at every deterministic safe point.
//
// The pages. Each page's digest is kept between points; at a point only the pages the write watch
// (mem.h) says were written since the last are hashed again (all of them where the guest is not paged,
// and at the first point). A page with a frame is hashed through the frame's own view (no fault, the
// MMU's bits untouched); one with nothing anywhere (never touched, or dropped as zero) is a zero page;
// one in the swap file, the page cache or its file is read through the window, so it faults in as it
// would for the play step `dump`. None of it moves the deterministic mode's clock (the SD card's time is
// not the guest's), so a run with the compare is the same game as one without.
#include "xbox/runtime/lockstep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/backtrace.h"
#include "wl/platform/fs.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mem_internal.h"
#include "xbox/runtime/play.h"
#include "xbox/runtime/thread.h"

#if defined(WL_XBRT_HAVE_NV2A)
#include "xbox/gpu/nv2a.h"
#endif
#if defined(__GLIBC__) && !defined(__PPC__)
#include <execinfo.h>
#define LS_GLIBC_BACKTRACE 1
#endif

#define TAG "lockstep"
#define PAGES_PER_REGION (1u << (WL_XB_LOCKSTEP_REGION_SHIFT - WL_XB_PAGE_SHIFT))
#define LINE 440u           // a log line's text at most (wl_log_write's 512 with its tag)
#define GPU_QUEUE 128u      // flips kept between two points
#define PAGE_LINES_MAX 2048u // pages listed at one point of the window
#define MAP_RUNS_MAX 4096u
#define CHAIN 10u           // return addresses of a watch's change

volatile uint32_t g_wl_xb_lockstep_watching;

static struct {
    bool on;
    WlXbLockstepConfig cfg;
    char out_dir[WL_FS_PATH_MAX];
    char title_dir[WL_FS_PATH_MAX];
    uint32_t pages, regions;
    uint32_t *ph;     // [pages] each page's digest
    uint32_t *rh;     // [regions] each region's digest as last logged
    uint32_t zero;    // a zero page's digest
    uint32_t *rs;     // [regions] each region's write watch since the last point (0: none: its pages hashed again)
    uint32_t point;   // points made
    uint32_t frame;   // the harness's frame now
    uint32_t map_sum; // the user mapping's digest as last logged
    bool map_said;
    // the GPU: a running digest of every word the pusher took, in order (however the words come)
    uint32_t gh, gwords, gflips;
    uint32_t gq_n, gq_lost;
    uint32_t missed, missed_point; // verify: pages changed that the write watch did not see (all, this point)
    uint32_t gq[GPU_QUEUE][3]; // flip, words, digest
    // the watch
    uint32_t wphys, wn;
    const uint8_t *wptr;
    uint8_t wcopy[WL_XB_LOCKSTEP_WATCH_MAX];
    bool warmed, wpinned;
    uint32_t wchanges, wlogged;
    // a line being made
    char line[LINE + 64];
    size_t len;
} L;

// ---- digests -----------------------------------------------------------------------------------

static inline uint32_t le32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    v = __builtin_bswap32(v); // (lwbrx)
#endif
    return v;
}

static inline uint32_t mix32(uint32_t h) {
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    return h ^ (h >> 16);
}

// Four lanes, each (lane ^ word) * odd: for given words a lane's step is a bijection, so a single word
// changed anywhere always changes its lane, and more changes cancel only by chance (not by a pattern,
// as rotations and xors do for the same change 512 bytes apart).
uint32_t wl_xb_lockstep_page_hash(const uint8_t *page) {
    uint32_t a = 0x9E3779B9u, b = 0x85EBCA6Bu, c = 0xC2B2AE35u, d = 0x27D4EB2Fu;
    if (!L.cfg.nan_exact) {
        // the default NaN's two signs alike (lockstep.h, nanexact)
        for (uint32_t i = 0; i < WL_XB_PAGE; i += 16u) {
            a = (a ^ wl_xb_lockstep_nan_fold(le32(page + i))) * 0x01000193u;
            b = (b ^ wl_xb_lockstep_nan_fold(le32(page + i + 4u))) * 0x9E3779B1u;
            c = (c ^ wl_xb_lockstep_nan_fold(le32(page + i + 8u))) * 0x85EBCA77u;
            d = (d ^ wl_xb_lockstep_nan_fold(le32(page + i + 12u))) * 0xC2B2AE3Du;
        }
        return mix32(a ^ mix32(b ^ mix32(c ^ mix32(d))));
    }
    for (uint32_t i = 0; i < WL_XB_PAGE; i += 16u) {
        a = (a ^ le32(page + i)) * 0x01000193u;
        b = (b ^ le32(page + i + 4u)) * 0x9E3779B1u;
        c = (c ^ le32(page + i + 8u)) * 0x85EBCA77u;
        d = (d ^ le32(page + i + 12u)) * 0xC2B2AE3Du;
    }
    return mix32(a ^ mix32(b ^ mix32(c ^ mix32(d))));
}

static uint32_t words_hash(uint32_t h, const uint32_t *w, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        h = (h ^ w[i]) * 0x9E3779B1u;
        h ^= h >> 15;
    }
    return h;
}

static uint32_t region_hash(uint32_t r) {
    return mix32(words_hash(0x2545F491u ^ r, L.ph + r * PAGES_PER_REGION, PAGES_PER_REGION));
}

// Page `p`'s bytes hashed (the lock held).
static uint32_t hash_page(uint32_t p) {
    if (g_xb_pg_frames != 0) {
        uint32_t lv = wl_xb_mmu_lock();
        uint32_t f = g_xb_pg_frame[p], slot = g_xb_pg_slot[p];
        bool io = (g_xb_pg_flags[p] & WL_XB_PG_IO) != 0;
        if (f != 0 && !io) {
            uint32_t h = wl_xb_lockstep_page_hash(wl_xb_mmu_frame_ptr(p, f));
            wl_xb_mmu_unlock(lv);
            return h;
        }
        wl_xb_mmu_unlock(lv);
        if (f == 0 && slot == 0 && !io) {
            return L.zero; // (never touched, or dropped as zero: a touch would zero-fill it)
        }
    }
    return wl_xb_lockstep_page_hash((const uint8_t *)wl_xb_phys_ptr(p << WL_XB_PAGE_SHIFT));
}

// ---- lines ---------------------------------------------------------------------------------------

static void line_begin(const char *fmt, uint32_t v) {
    L.len = (size_t)snprintf(L.line, sizeof L.line, fmt, (unsigned)v);
}

static void line_flush(void) {
    WL_LOG_I(TAG, "%s", L.line);
}

// Appends ` item` to the line; a full line goes out and the next starts with `head` again.
static void line_item(const char *head, const char *item) {
    size_t n = strlen(item);
    if (L.len + 1u + n > LINE) {
        line_flush();
        L.len = (size_t)snprintf(L.line, sizeof L.line, "p=%u %s", (unsigned)L.point, head);
    }
    L.line[L.len++] = ' ';
    memcpy(L.line + L.len, item, n + 1u);
    L.len += n;
}

// ---- the settings ------------------------------------------------------------------------------

void wl_xb_lockstep_config_default(WlXbLockstepConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->every = 30;
    cfg->from = 1;
    cfg->to = 0;
    cfg->watch_max = 4000;
}

static bool num(const char *s, int base, uint32_t *out, const char **end) {
    char *e;
    unsigned long v = strtoul(s, &e, base);
    if (e == s || v > 0xFFFFFFFFul) {
        return false;
    }
    *out = (uint32_t)v;
    *end = e;
    return true;
}

static WlResult bad(char *why, size_t cap, const char *word) {
    if (why != NULL && cap != 0) {
        snprintf(why, cap, "\"%s\" is not a lockstep setting (or its value is out of range)", word);
    }
    return WL_ERR_ARG;
}

WlResult wl_xb_lockstep_parse(const char *text, WlXbLockstepConfig *cfg, char *why, size_t why_cap) {
    wl_xb_lockstep_config_default(cfg);
    if (why != NULL && why_cap != 0) {
        why[0] = '\0';
    }
    const char *s = text != NULL ? text : "";
    char word[96];
    for (;;) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
            s++;
        }
        if (*s == '\0') {
            break;
        }
        if (*s == '#') { // a comment to the line's end
            while (*s != '\0' && *s != '\n') {
                s++;
            }
            continue;
        }
        size_t n = 0;
        while (s[n] != '\0' && s[n] != ' ' && s[n] != '\t' && s[n] != '\r' && s[n] != '\n') {
            n++;
        }
        if (n >= sizeof word) {
            return bad(why, why_cap, "(a word too long)");
        }
        memcpy(word, s, n);
        word[n] = '\0';
        s += n;
        const char *v = strchr(word, '=');
        v = v != NULL ? v + 1 : "";
        const char *e = NULL;
        uint32_t x = 0, y = 0;
        if (strncmp(word, "every=", 6) == 0) {
            if (!num(v, 10, &x, &e) || *e != '\0' || x == 0) {
                return bad(why, why_cap, word);
            }
            cfg->every = x;
        } else if (strncmp(word, "from=", 5) == 0) {
            if (!num(v, 10, &x, &e) || *e != '\0') {
                return bad(why, why_cap, word);
            }
            cfg->from = x;
        } else if (strncmp(word, "to=", 3) == 0) {
            if (!num(v, 10, &x, &e) || *e != '\0') {
                return bad(why, why_cap, word);
            }
            cfg->to = x;
        } else if (strncmp(word, "max=", 4) == 0) {
            if (!num(v, 10, &x, &e) || *e != '\0') {
                return bad(why, why_cap, word);
            }
            cfg->watch_max = x;
        } else if (strncmp(word, "pages=", 6) == 0) {
            const char *q = v;
            for (;;) {
                if (cfg->range_n == WL_XB_LOCKSTEP_RANGES || !num(q, 16, &x, &e) || *e != '-' ||
                    !num(e + 1, 16, &y, &e) || y <= x) {
                    return bad(why, why_cap, word);
                }
                cfg->range_lo[cfg->range_n] = x & ~(WL_XB_PAGE - 1u);
                cfg->range_hi[cfg->range_n] = (y + WL_XB_PAGE - 1u) & ~(WL_XB_PAGE - 1u);
                cfg->range_n++;
                if (*e == '\0') {
                    break;
                }
                if (*e != ',') {
                    return bad(why, why_cap, word);
                }
                q = e + 1;
            }
        } else if (strcmp(word, "dump=all") == 0) {
            cfg->dump_window = true;
        } else if (strncmp(word, "dump=", 5) == 0) {
            const char *q = v;
            for (;;) {
                if (cfg->dump_n == WL_XB_LOCKSTEP_DUMPS || !num(q, 10, &x, &e)) {
                    return bad(why, why_cap, word);
                }
                cfg->dump_frame[cfg->dump_n++] = x;
                if (*e == '\0') {
                    break;
                }
                if (*e != ',') {
                    return bad(why, why_cap, word);
                }
                q = e + 1;
            }
        } else if (strncmp(word, "watch=", 6) == 0) {
            if (!num(v, 16, &x, &e) || *e != ':' || !num(e + 1, 10, &y, &e) || *e != '\0' || y == 0 ||
                y > WL_XB_LOCKSTEP_WATCH_MAX) {
                return bad(why, why_cap, word);
            }
            cfg->watch_va = x;
            cfg->watch_bytes = y;
        } else if (strcmp(word, "next") == 0) {
            cfg->use_next = true;
        } else if (strncmp(word, "ref=", 4) == 0) {
            if (v[0] == '\0' || strlen(v) >= sizeof cfg->ref) {
                return bad(why, why_cap, word);
            }
            snprintf(cfg->ref, sizeof cfg->ref, "%s", v);
        } else if (strcmp(word, "verify") == 0) {
            cfg->verify = true;
        } else if (strcmp(word, "nogpu") == 0) {
            cfg->no_gpu = true;
        } else if (strcmp(word, "nanexact") == 0) {
            cfg->nan_exact = true;
        } else {
            return bad(why, why_cap, word);
        }
    }
    return WL_OK;
}

// ---- the GPU -------------------------------------------------------------------------------------

void wl_xb_lockstep_gpu_words(void *user, const uint8_t *words, uint32_t bytes, uint32_t flips) {
    (void)user;
    uint32_t h = L.gh;
    for (uint32_t i = 0; i + 4u <= bytes; i += 4u) {
        h = (h ^ le32(words + i)) * 0x9E3779B1u;
        h ^= h >> 15;
    }
    L.gh = h;
    L.gwords += bytes / 4u;
    if (flips != L.gflips) {
        L.gflips = flips;
        if (L.gq_n < GPU_QUEUE) {
            L.gq[L.gq_n][0] = flips;
            L.gq[L.gq_n][1] = L.gwords;
            L.gq[L.gq_n][2] = h;
            L.gq_n++;
        } else {
            L.gq_lost++;
        }
    }
}

// ---- the start -----------------------------------------------------------------------------------

static bool in_ranges(uint32_t phys) {
    if (L.cfg.range_n == 0) {
        return true;
    }
    for (uint32_t i = 0; i < L.cfg.range_n; i++) {
        if (phys >= L.cfg.range_lo[i] && phys < L.cfg.range_hi[i]) {
            return true;
        }
    }
    return false;
}

static void say_config(void) {
    const WlXbLockstepConfig *c = &L.cfg;
    char ranges[160] = "", dumps[96] = "";
    size_t n = 0;
    for (uint32_t i = 0; i < c->range_n && n < sizeof ranges - 24u; i++) {
        n += (size_t)snprintf(ranges + n, sizeof ranges - n, "%s%x-%x", i != 0 ? "," : "", (unsigned)c->range_lo[i],
                              (unsigned)c->range_hi[i]);
    }
    n = 0;
    for (uint32_t i = 0; i < c->dump_n && n < sizeof dumps - 12u; i++) {
        n += (size_t)snprintf(dumps + n, sizeof dumps - n, "%s%u", i != 0 ? "," : "", (unsigned)c->dump_frame[i]);
    }
#if defined(__wii__)
    const char *where = "wii";
#elif defined(__PPC__)
    const char *where = "ppc-be";
#else
    const char *where = "host";
#endif
    WL_LOG_I(TAG, "v1 %s every=%u from=%u to=%u pages=%s dump=%s watch=%x:%u max=%u gpu=%s ram_pages=%u region_kb=%u "
                  "deterministic=%u nan=%s",
             where, (unsigned)c->every, (unsigned)c->from, (unsigned)c->to, ranges[0] != '\0' ? ranges : "all",
             c->dump_window ? "all" : dumps[0] != '\0' ? dumps : "none", (unsigned)c->watch_va, (unsigned)c->watch_bytes, (unsigned)c->watch_max,
             c->no_gpu ? "off" : "on", (unsigned)L.pages, 1u << (WL_XB_LOCKSTEP_REGION_SHIFT - 10u),
             wl_xb_deterministic() ? 1u : 0u, c->nan_exact ? "exact" : "fold");
    if (!wl_xb_deterministic()) {
        WL_LOG_W(TAG, "not the deterministic mode (the file deterministic, WL_XB_DETERMINISTIC=1): the digests are "
                      "this run's alone and do not compare with another's");
    }
}

// ---- the host's points as the run goes (ref=) ----------------------------------------------------
// The file (lockstep_compare.py --ref, from the host's log of the same script): a header, then for each of the host's
// points "P <frame> <ns> <all> <gpu>" and the regions it changed, "<region>=<digest>" tokens, read a buffer at a time.
// At each point of this run with a host point at the same frame the two are compared; at the first that differs the
// regions that differ are said, dumped (lockstep_f<frame>.bin) and written with the window that holds the parting
// into <title folder>/lockstep.next, which the next run's setting `next` takes (the next app on the same SD card).
#define REF_BUF 4096u
#define REF_NEXT_REGIONS 4u

static struct {
    WlPlatformFile *f;
    uint64_t off, size;
    char buf[REF_BUF];
    uint32_t n, at;
    uint32_t *hr; // [regions] the host's region digests at `frame`
    bool have, pending_p, diverged, said_end, any_time;
    uint32_t frame, last_good, agreed, diverged_at;
    unsigned long long t;
    char all[12], gpu[48];
    char nan[8]; // the reference's nan= ("": a reference made before nanexact, its digests exact)
} R;

static int ref_getc(void) {
    if (R.at == R.n) {
        if (R.off >= R.size) {
            return -1;
        }
        uint32_t n = R.size - R.off < REF_BUF ? (uint32_t)(R.size - R.off) : REF_BUF;
        if (wl_platform_fs_read_at(R.f, R.off, R.buf, n) != WL_OK) {
            R.off = R.size;
            return -1;
        }
        R.off += n;
        R.n = n;
        R.at = 0;
    }
    return (unsigned char)R.buf[R.at++];
}

static bool ref_tok(char *out, size_t cap) {
    int c;
    do {
        c = ref_getc();
    } while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
    if (c < 0) {
        return false;
    }
    size_t n = 0;
    while (c >= 0 && c != ' ' && c != '\n' && c != '\r' && c != '\t') {
        if (n + 1u < cap) {
            out[n++] = (char)c;
        }
        c = ref_getc();
    }
    out[n] = '\0';
    return true;
}

// The host's next point, its regions' changes applied: false at the file's end.
static bool ref_read(void) {
    char tok[64], f[16], t[24];
    while (!R.pending_p) {
        if (!ref_tok(tok, sizeof tok)) {
            return false;
        }
        R.pending_p = strcmp(tok, "P") == 0;
        if (strncmp(tok, "nan=", 4) == 0) {
            snprintf(R.nan, sizeof R.nan, "%.7s", tok + 4); // (the header's settings, before the first point)
        }
    }
    R.pending_p = false;
    if (!ref_tok(f, sizeof f) || !ref_tok(t, sizeof t) || !ref_tok(R.all, sizeof R.all) || !ref_tok(R.gpu, sizeof R.gpu)) {
        return false;
    }
    R.frame = (uint32_t)strtoul(f, NULL, 10);
    R.any_time = strcmp(t, "-") == 0; // (a reference without times: a test's, outside the deterministic mode)
    R.t = strtoull(t, NULL, 10);
    while (ref_tok(tok, sizeof tok)) {
        if (strcmp(tok, "P") == 0) {
            R.pending_p = true;
            break;
        }
        char *eq = strchr(tok, '=');
        unsigned long r = strtoul(tok, NULL, 16);
        if (eq != NULL && r < L.regions) {
            R.hr[r] = (uint32_t)strtoul(eq + 1, NULL, 16);
        }
    }
    return true;
}

static void ref_close(void) {
    if (R.f != NULL) {
        wl_platform_fs_close(R.f);
    }
    free(R.hr);
    memset(&R, 0, sizeof R);
}

static void ref_open(void) {
    char path[WL_FS_PATH_MAX + 112];
    const char *ref = L.cfg.ref;
    if (strchr(ref, ':') != NULL || ref[0] == '/') {
        snprintf(path, sizeof path, "%s", ref);
    } else {
        snprintf(path, sizeof path, "%s/%s", L.title_dir, ref);
    }
    ref_close();
    R.hr = calloc(L.regions, sizeof *R.hr);
    if (R.hr == NULL || !wl_platform_fs_exists(path) || wl_platform_fs_open(path, WL_FILE_READ, &R.f) != WL_OK) {
        WL_LOG_E(TAG, "ref: cannot read %s: no compare as it goes", path);
        ref_close();
        return;
    }
    R.size = wl_platform_fs_size(R.f);
    R.have = ref_read();
    WL_LOG_I(TAG, "ref: %s, %llu bytes, the host's first point at frame %u", path, (unsigned long long)R.size,
             R.have ? (unsigned)R.frame : 0u);
    const char *mine = L.cfg.nan_exact ? "exact" : "fold";
    if (strcmp(R.nan[0] != '\0' ? R.nan : "exact", mine) != 0) {
        WL_LOG_W(TAG, "ref: its digests were made with nan=%s, this run's with nan=%s: a page holding the default NaN "
                      "differs over that alone (remake the reference, or set %s)",
                 R.nan[0] != '\0' ? R.nan : "exact (made before the setting)", mine,
                 L.cfg.nan_exact ? "no nanexact" : "nanexact");
    }
}

static void dump_ranges(uint32_t frame, const uint32_t *lo, const uint32_t *hi, uint32_t n);

// The first point that differs from the host's: what differs said, dumped, and the next run's window written.
static void ref_diverged(uint32_t frame, unsigned long long t, const char *all, const char *gpu) {
    R.diverged = true;
    WL_LOG_W(TAG, "ref: FIRST DIFFERENCE at frame %u (the host's game agreed at %u points, the last at frame %u): "
                  "t=%llu (host %llu) all=%s (host %s) gpu=%s (host %s)",
             (unsigned)frame, (unsigned)R.agreed, (unsigned)R.last_good, t, R.t, all, R.all, gpu, R.gpu);
    uint32_t lo[REF_NEXT_REGIONS], hi[REF_NEXT_REGIONS], n = 0, differ = 0;
    char item[24];
    line_begin("ref: p=%u regions differing:", L.point);
    for (uint32_t r = 0; r < L.regions; r++) {
        if (R.hr[r] == L.rh[r]) {
            continue;
        }
        differ++;
        if (n < REF_NEXT_REGIONS) {
            lo[n] = r << WL_XB_LOCKSTEP_REGION_SHIFT;
            hi[n] = (r + 1u) << WL_XB_LOCKSTEP_REGION_SHIFT;
            n++;
        }
        if (differ <= 256u) {
            snprintf(item, sizeof item, "%x", (unsigned)r);
            line_item("regions differing:", item);
        }
    }
    snprintf(item, sizeof item, "(%u)", (unsigned)differ);
    line_item("regions differing:", item);
    line_flush();
    // the next run: a point at each frame from the last that agreed (a watch there begins where both were the same
    // game), the first regions' pages, and this frame's dump, the one made here, for the host's run of the same
    // settings to make too
    char text[256];
    size_t len = (size_t)snprintf(text, sizeof text, "every=%u from=%u to=%u", (unsigned)L.cfg.every,
                                  (unsigned)(R.last_good != 0 ? R.last_good : 1u), (unsigned)frame);
    for (uint32_t i = 0; i < n; i++) {
        len += (size_t)snprintf(text + len, sizeof text - len, "%s%x-%x", i == 0 ? " pages=" : ",", (unsigned)lo[i],
                                (unsigned)hi[i]);
    }
    if (n != 0) {
        len += (size_t)snprintf(text + len, sizeof text - len, " dump=%u", (unsigned)frame);
    }
    len += (size_t)snprintf(text + len, sizeof text - len, "\n");
    R.diverged_at = frame;
    char path[WL_FS_PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/lockstep.next", L.title_dir);
    WlLogStream *s = wl_platform_log_stream_open(path);
    if (s != NULL) {
        (void)wl_platform_log_stream_write(s, text, (uint32_t)len);
        wl_platform_log_stream_close(s);
        WL_LOG_I(TAG, "ref: the next run's settings (the setting next) in %s: %.*s", path, (int)(len - 1u), text);
    } else {
        WL_LOG_E(TAG, "ref: cannot write %s; the next run's settings: %.*s", path, (int)(len - 1u), text);
    }
    if (n != 0) {
        dump_ranges(frame, lo, hi, n); // (the same bytes the next run dumps at this frame: a deterministic run)
    }
}

// This run's point at `frame` against the host's at the same frame.
static void ref_check(uint32_t frame, unsigned long long t, const char *all, const char *gpu) {
    if (R.f == NULL || R.diverged) {
        return;
    }
    while (R.have && R.frame < frame) {
        R.have = ref_read();
    }
    if (!R.have) {
        if (!R.said_end) {
            R.said_end = true;
            WL_LOG_I(TAG, "ref: the host's points end before frame %u: the same game at all %u points, the last at "
                          "frame %u", (unsigned)frame, (unsigned)R.agreed, (unsigned)R.last_good);
        }
        return;
    }
    if (R.frame != frame) {
        return; // (the host has no point here)
    }
    if ((t == R.t || R.any_time) && strcmp(all, R.all) == 0 && strcmp(gpu, R.gpu) == 0) {
        R.agreed++;
        R.last_good = frame;
        return;
    }
    ref_diverged(frame, t, all, gpu);
}

WlResult wl_xb_lockstep_begin(const WlXbLockstepConfig *cfg, const char *title_dir, const char *out_dir) {
    if (L.on) {
        return WL_ERR_STATE;
    }
    uint32_t pages = g_xb_ram_pages;
    if (pages == 0 || (pages % PAGES_PER_REGION) != 0) {
        WL_LOG_W(TAG, "no guest RAM to compare (%u pages)", (unsigned)pages);
        return WL_ERR_STATE;
    }
    uint32_t *ph = calloc(pages, sizeof *ph);
    uint32_t *rh = calloc(pages / PAGES_PER_REGION, sizeof *rh);
    uint32_t *rs = calloc(pages / PAGES_PER_REGION, sizeof *rs);
    if (ph == NULL || rh == NULL || rs == NULL) {
        free(ph);
        free(rh);
        free(rs);
        WL_LOG_E(TAG, "no memory for the digests (%u KB)", (unsigned)((pages + pages / PAGES_PER_REGION) * 4u / 1024u));
        return WL_ERR_NOMEM;
    }
    memset(&L, 0, sizeof L);
    L.cfg = *cfg;
    snprintf(L.out_dir, sizeof L.out_dir, "%s", out_dir != NULL ? out_dir : ".");
    snprintf(L.title_dir, sizeof L.title_dir, "%s", title_dir != NULL ? title_dir : ".");
    L.pages = pages;
    L.regions = pages / PAGES_PER_REGION;
    L.ph = ph;
    L.rh = rh;
    L.rs = rs;
    static const uint8_t zero[WL_XB_PAGE];
    L.zero = wl_xb_lockstep_page_hash(zero);
    say_config();
    if (cfg->ref[0] != '\0') {
        ref_open();
    }
#if defined(WL_XBRT_HAVE_NV2A)
    if (!cfg->no_gpu) {
        wl_nv2a_words_user = NULL;
        wl_nv2a_words_hook = wl_xb_lockstep_gpu_words;
    }
#endif
    L.on = true;
    return WL_OK;
}

bool wl_xb_lockstep_active(void) {
    return L.on;
}

// A small text file's bytes (a NUL after them): false when it is not there.
static bool read_text(const char *path, char *text, size_t cap) {
    WlPlatformFile *f = NULL;
    text[0] = '\0';
    if (!wl_platform_fs_exists(path) || wl_platform_fs_open(path, WL_FILE_READ, &f) != WL_OK) {
        return false;
    }
    uint64_t size = wl_platform_fs_size(f);
    uint32_t n = size < cap - 1u ? (uint32_t)size : (uint32_t)cap - 1u;
    if (n != 0 && wl_platform_fs_read_at(f, 0, text, n) == WL_OK) {
        text[n] = '\0';
    }
    wl_platform_fs_close(f);
    return true;
}

void wl_xb_lockstep_start(const char *title_dir, const char *out_dir) {
    char text[1024] = "";
    char path[WL_FS_PATH_MAX + 16];
    bool have = false;
#if !defined(__wii__)
    const char *env = getenv("WL_XB_LOCKSTEP");
    if (env != NULL && env[0] != '\0') {
        if (strcmp(env, "0") == 0) {
            return; // (off, the title folder's file too)
        }
        snprintf(text, sizeof text, "%s", strcmp(env, "1") == 0 ? "" : env);
        have = true;
    }
#endif
    if (!have && title_dir != NULL) {
        snprintf(path, sizeof path, "%s/lockstep", title_dir);
        have = read_text(path, text, sizeof text);
    }
    if (!have) {
        return;
    }
    WlXbLockstepConfig cfg;
    char why[128];
    if (wl_xb_lockstep_parse(text, &cfg, why, sizeof why) != WL_OK) {
        WL_LOG_E(TAG, "off: %s", why);
        return;
    }
    if (cfg.use_next) {
        // the settings an earlier run's compare with the host wrote (ref_diverged)
        snprintf(path, sizeof path, "%s/lockstep.next", title_dir != NULL ? title_dir : ".");
        char next[512];
        if (!read_text(path, next, sizeof next)) {
            // (the run before agreed with the host, or had no ref=: this run is its own settings, an SD card's second
            // app then a check of its own reference, the hard disk folder the first left)
            WL_LOG_W(TAG, "next: no %s (a run with ref= writes it where it finds the host's game left): this run's own "
                          "settings",
                     path);
            (void)wl_xb_lockstep_begin(&cfg, title_dir, out_dir);
            return;
        }
        // its settings, then this run's own words but `next` (a ref= to compare the window with the host's too)
        char merged[sizeof next + sizeof text + 2u];
        size_t m = (size_t)snprintf(merged, sizeof merged, "%s", next);
        while (m != 0 && (merged[m - 1u] == '\n' || merged[m - 1u] == '\r')) {
            merged[--m] = '\0';
        }
        for (char *w = strtok(text, " \t\r\n"); w != NULL; w = strtok(NULL, " \t\r\n")) {
            if (strcmp(w, "next") != 0 && w[0] != '#' && m < sizeof merged - 1u) {
                m += (size_t)snprintf(merged + m, sizeof merged - m, " %s", w);
            }
        }
        if (wl_xb_lockstep_parse(merged, &cfg, why, sizeof why) != WL_OK) {
            WL_LOG_E(TAG, "off: %s: %s", path, why);
            return;
        }
        WL_LOG_I(TAG, "next: the settings of %s and this run's: %s", path, merged);
    }
    (void)wl_xb_lockstep_begin(&cfg, title_dir, out_dir);
}


// ---- a point -----------------------------------------------------------------------------------

// User space's mapping as runs of virtual pages on consecutive physical pages, when it changed.
static void say_map(void) {
    const uint32_t n = WL_XB_USER_LIMIT >> WL_XB_PAGE_SHIFT;
    if (g_xb_va2phys == NULL) {
        return;
    }
    uint32_t sum = mix32(words_hash(0x6A09E667u, (const uint32_t *)(const void *)g_xb_va2phys, n / 2u));
    if (L.map_said && sum == L.map_sum) {
        return;
    }
    L.map_sum = sum;
    L.map_said = true;
    uint32_t runs = 0;
    L.len = (size_t)snprintf(L.line, sizeof L.line, "map");
    for (uint32_t v = 0; v < n && runs < MAP_RUNS_MAX;) {
        uint32_t p1 = g_xb_va2phys[v];
        if (p1 == 0) {
            v++;
            continue;
        }
        uint32_t k = 1;
        while (v + k < n && g_xb_va2phys[v + k] == p1 + k) {
            k++;
        }
        char item[32];
        snprintf(item, sizeof item, "%x:%x:%u", (unsigned)(v << WL_XB_PAGE_SHIFT),
                 (unsigned)((p1 - 1u) << WL_XB_PAGE_SHIFT), (unsigned)k);
        size_t m = strlen(item);
        if (L.len + 1u + m > LINE) {
            line_flush();
            L.len = (size_t)snprintf(L.line, sizeof L.line, "map");
        }
        L.line[L.len++] = ' ';
        memcpy(L.line + L.len, item, m + 1u);
        L.len += m;
        runs++;
        v += k;
    }
    line_flush();
    WL_LOG_I(TAG, "map end p=%u runs=%u%s", (unsigned)L.point, (unsigned)runs, runs >= MAP_RUNS_MAX ? " (cut)" : "");
}

static bool in_window(uint32_t frame) {
    return L.cfg.to >= L.cfg.from && frame >= L.cfg.from && frame <= L.cfg.to;
}

// `verify`: a page the watch says was not written since the last point, hashed anyway when it has a frame (no
// fault): true, its digest in *h, when its bytes changed all the same (a store the watch missed: counted in the
// point's line, the first ones logged with the page's state).
static bool verify_page(uint32_t p, uint32_t *h) {
    if (!L.cfg.verify || L.point == 0) {
        return false;
    }
    uint32_t got, f = 0, slot = 0, flags = 0;
    if (g_xb_pg_frames == 0) {
        got = wl_xb_lockstep_page_hash((const uint8_t *)wl_xb_phys_ptr(p << WL_XB_PAGE_SHIFT));
    } else {
        uint32_t lv = wl_xb_mmu_lock();
        f = g_xb_pg_frame[p];
        slot = g_xb_pg_slot[p];
        flags = g_xb_pg_flags[p];
        if (f == 0 || (flags & WL_XB_PG_IO) != 0) {
            wl_xb_mmu_unlock(lv);
            return false;
        }
        got = wl_xb_lockstep_page_hash(wl_xb_mmu_frame_ptr(p, f));
        wl_xb_mmu_unlock(lv);
    }
    if (got == L.ph[p]) {
        return false;
    }
    L.missed++;
    L.missed_point++;
    if (L.missed <= 24u) {
        WL_LOG_W(TAG, "verify: page %x (phys %x) changed though the write watch saw no store since the last point: "
                      "frame %u, flags %02x, slot %x, epoch %u",
                 (unsigned)p, (unsigned)(p << WL_XB_PAGE_SHIFT), (unsigned)f, (unsigned)flags, (unsigned)slot,
                 g_xb_pg_wgen != NULL ? (unsigned)g_xb_pg_wgen[p] : 0u);
    }
    *h = got;
    return true;
}

static void point(uint32_t frame) {
    const bool fine = in_window(frame);
    uint32_t changed_regions = 0, changed_pages = 0, hashed = 0;
    uint64_t t = wl_xb_time_ns();
    // (the regions first, then the pages: the lines say the point's number, made before the page lines)
    static uint16_t changed[PAGE_LINES_MAX];
    uint32_t listed = 0, unlisted = 0;
    // the regions' and pages' digests: what was written since the last point hashed again
    static uint32_t *rlist;
    static uint32_t rlist_cap;
    if (rlist_cap < L.regions) {
        free(rlist);
        rlist = calloc(L.regions, sizeof *rlist);
        rlist_cap = rlist != NULL ? L.regions : 0u;
        if (rlist == NULL) {
            WL_LOG_E(TAG, "no memory for a point");
            return;
        }
    }
    for (uint32_t r = 0; r < L.regions; r++) {
        uint32_t first = r * PAGES_PER_REGION;
        const uint32_t stamp = L.point != 0 ? L.rs[r] : 0u;
        const bool region_written =
            stamp == 0 || wl_xb_phys_written(first << WL_XB_PAGE_SHIFT, WL_XB_PAGE * PAGES_PER_REGION, stamp);
        if (!region_written && !L.cfg.verify) {
            continue;
        }
        for (uint32_t p = first; p < first + PAGES_PER_REGION; p++) {
            uint32_t h;
            if (region_written && (stamp == 0 || wl_xb_phys_written(p << WL_XB_PAGE_SHIFT, WL_XB_PAGE, stamp))) {
                h = hash_page(p);
                hashed++;
            } else if (!verify_page(p, &h)) {
                continue; // (the watch says unwritten: the digest stands)
            }
            if (h == L.ph[p] && L.point != 0) {
                continue;
            }
            L.ph[p] = h;
            changed_pages++;
            if (fine && in_ranges(p << WL_XB_PAGE_SHIFT)) {
                if (listed < PAGE_LINES_MAX) {
                    changed[listed++] = (uint16_t)p;
                } else {
                    unlisted++;
                }
            }
        }
        uint32_t d = region_hash(r);
        if (d != L.rh[r] || L.point == 0) {
            L.rh[r] = d;
            rlist[changed_regions++] = r;
        }
    }
    // The watch, by region: one whose stores cannot all be seen (the host: a pinned page, open for writing for good;
    // nowhere where the guest is not paged) has no stamp, and its pages are hashed again at each point. A region armed
    // once keeps the watch (a page freed loses it and is taken as written: the look above gives it back), and the
    // looks above took its pages' stores into their epochs, so its next stamp is the epoch now (had once, from the
    // first region armed again, or one page's watch) rather than another arming of its pages (a call to the MMU each).
    uint32_t now = 0;
    for (uint32_t r = 0; r < L.regions; r++) {
        if (L.point == 0 || L.rs[r] == 0) {
            L.rs[r] = wl_xb_phys_watch(r << WL_XB_LOCKSTEP_REGION_SHIFT, WL_XB_PAGE * PAGES_PER_REGION);
            now = now != 0 ? now : L.rs[r];
        }
    }
    for (uint32_t r = 0; r < L.regions && now == 0 && L.point != 0; r++) {
        for (uint32_t p = 0; p < PAGES_PER_REGION && L.rs[r] != 0 && now == 0; p++) {
            now = wl_xb_phys_watch((r << WL_XB_LOCKSTEP_REGION_SHIFT) + p * WL_XB_PAGE, WL_XB_PAGE); // (the epoch now)
        }
    }
    for (uint32_t r = 0; r < L.regions && L.point != 0; r++) {
        L.rs[r] = L.rs[r] != 0 ? now : 0u;
    }
    uint32_t all = mix32(words_hash(0x3C6EF372u, L.rh, L.regions));
    char gpu[48] = "off";
    if (!L.cfg.no_gpu) {
        snprintf(gpu, sizeof gpu, "%u,%u,%08x", (unsigned)L.gflips, (unsigned)L.gwords, (unsigned)L.gh);
    }
    char missed[24] = "";
    if (L.cfg.verify) {
        snprintf(missed, sizeof missed, " missed=%u", (unsigned)L.missed_point);
        L.missed_point = 0;
    }
    WL_LOG_I(TAG, "p=%u f=%u vb=%u t=%llu all=%08x gpu=%s n=%u pages=%u hashed=%u%s%s", (unsigned)L.point,
             (unsigned)frame, (unsigned)wl_xb_vblank_count(), (unsigned long long)t, (unsigned)all, gpu,
             (unsigned)changed_regions, (unsigned)changed_pages, (unsigned)hashed, fine ? " window" : "", missed);
    char item[40];
    if (changed_regions != 0) {
        line_begin("p=%u r", L.point);
        for (uint32_t i = 0; i < changed_regions; i++) {
            snprintf(item, sizeof item, "%x=%08x", (unsigned)rlist[i], (unsigned)L.rh[rlist[i]]);
            line_item("r", item);
        }
        line_flush();
    }
    if (L.gq_n != 0 || L.gq_lost != 0) {
        line_begin("p=%u g", L.point);
        for (uint32_t i = 0; i < L.gq_n; i++) {
            snprintf(item, sizeof item, "%u:%u:%08x", (unsigned)L.gq[i][0], (unsigned)L.gq[i][1], (unsigned)L.gq[i][2]);
            line_item("g", item);
        }
        if (L.gq_lost != 0) {
            snprintf(item, sizeof item, "lost:%u", (unsigned)L.gq_lost);
            line_item("g", item);
        }
        line_flush();
        L.gq_n = 0;
        L.gq_lost = 0;
    }
    if (fine && (listed != 0 || unlisted != 0)) {
        line_begin("p=%u pg", L.point);
        for (uint32_t i = 0; i < listed; i++) {
            snprintf(item, sizeof item, "%x=%08x", (unsigned)changed[i], (unsigned)L.ph[changed[i]]);
            line_item("pg", item);
        }
        if (unlisted != 0) {
            snprintf(item, sizeof item, "more:%u", (unsigned)unlisted);
            line_item("pg", item);
        }
        line_flush();
    }
    say_map();
    char all_hex[12];
    snprintf(all_hex, sizeof all_hex, "%08x", (unsigned)all);
    ref_check(frame, (unsigned long long)t, all_hex, gpu);
    L.point++;
}

// ---- dumps ---------------------------------------------------------------------------------------

// [lo[i], hi[i]) of guest RAM into <run>_lockstep_f<frame>.bin in the output folder (the run's name: play.h; 4 MB
// at most), said in a line.
static void dump_ranges(uint32_t frame, const uint32_t *lo, const uint32_t *hi, uint32_t count) {
    char path[WL_FS_PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/%slockstep_f%u.bin", L.out_dir, wl_xb_play_run_prefix(), (unsigned)frame);
    WlLogStream *s = wl_platform_log_stream_open(path);
    if (s == NULL) {
        WL_LOG_E(TAG, "dump f=%u: cannot write %s", (unsigned)frame, path);
        return;
    }
    char ranges[200] = "";
    size_t n = 0;
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t a0 = lo[i], a1 = hi[i] < L.pages << WL_XB_PAGE_SHIFT ? hi[i] : L.pages << WL_XB_PAGE_SHIFT;
        if (a0 >= a1 || total + (a1 - a0) > WL_XB_LOCKSTEP_DUMP_MAX || n >= sizeof ranges - 24u) {
            continue; // (not written, not said: the file holds the ranges the line says, in order)
        }
        for (uint32_t a = a0; a < a1; a += WL_XB_PAGE) {
            (void)wl_platform_log_stream_write(s, wl_xb_phys_ptr(a), WL_XB_PAGE); // (faults in, as `dump` does)
        }
        total += a1 - a0;
        n += (size_t)snprintf(ranges + n, sizeof ranges - n, "%s%x-%x", n != 0 ? "," : "", (unsigned)a0, (unsigned)a1);
    }
    wl_platform_log_stream_close(s);
    WL_LOG_I(TAG, "dump f=%u %s %s bytes=%u", (unsigned)frame, path, n != 0 ? ranges : "none", (unsigned)total);
}

static void dump(uint32_t frame) {
    if (L.cfg.range_n == 0) {
        WL_LOG_W(TAG, "dump f=%u: no pages= given: nothing dumped", (unsigned)frame);
        return;
    }
    dump_ranges(frame, L.cfg.range_lo, L.cfg.range_hi, L.cfg.range_n);
}

// ---- the watch -----------------------------------------------------------------------------------

static void watch_arm(void) {
    uint32_t phys = 0;
    uint32_t va = L.cfg.watch_va;
    if (va >= WL_XB_WINDOW && va < WL_XB_WINDOW + (L.pages << WL_XB_PAGE_SHIFT)) {
        phys = va - WL_XB_WINDOW;
    } else if (!wl_xb_va_to_phys(va, &phys)) {
        WL_LOG_W(TAG, "watch %x: not guest memory now: no watch", (unsigned)va);
        L.warmed = true; // (not again)
        return;
    }
    if ((phys & (WL_XB_PAGE - 1u)) + L.cfg.watch_bytes > WL_XB_PAGE) {
        WL_LOG_W(TAG, "watch %x: %u bytes cross a page: cut to the page's end", (unsigned)va, (unsigned)L.cfg.watch_bytes);
        L.cfg.watch_bytes = WL_XB_PAGE - (phys & (WL_XB_PAGE - 1u));
    }
    L.wphys = phys;
    L.wn = L.cfg.watch_bytes;
    // pinned, so that the safe point's look never faults (the window's view of the page)
    L.wpinned = g_xb_pg_frames != 0 && wl_xb_mem_pin(WL_XB_WINDOW + (phys & ~(WL_XB_PAGE - 1u)), WL_XB_PAGE) == WL_OK;
    L.wptr = (const uint8_t *)wl_xb_phys_ptr(phys);
    memcpy(L.wcopy, L.wptr, L.wn);
#if defined(LS_GLIBC_BACKTRACE)
    void *warm[2];
    (void)backtrace(warm, 2); // (its first call loads the unwinder: not inside a safe point)
#endif
    L.warmed = true;
    char hex[2u * WL_XB_LOCKSTEP_WATCH_MAX + 1u];
    for (uint32_t i = 0; i < L.wn; i++) {
        snprintf(hex + 2u * i, 3, "%02x", L.wcopy[i]);
    }
    WL_LOG_I(TAG, "base %llx", (unsigned long long)(uintptr_t)&wl_xb_lockstep_frame);
    WL_LOG_I(TAG, "watch on f=%u va=%x phys=%x bytes=%u now %s%s", (unsigned)L.frame, (unsigned)va, (unsigned)phys,
             (unsigned)L.wn, hex, L.wpinned || g_xb_pg_frames == 0 ? "" : " (not pinned)");
    g_wl_xb_lockstep_watching = 1;
}

static void watch_disarm(void) {
    g_wl_xb_lockstep_watching = 0;
    if (L.wpinned) {
        wl_xb_mem_unpin(WL_XB_WINDOW + (L.wphys & ~(WL_XB_PAGE - 1u)), WL_XB_PAGE);
        L.wpinned = false;
    }
    WL_LOG_I(TAG, "watch off f=%u: %u changes, %u logged", (unsigned)L.frame, (unsigned)L.wchanges, (unsigned)L.wlogged);
    L.wptr = NULL;
}

void wl_xb_lockstep_safe_point(void) {
    const uint8_t *now = L.wptr;
    if (now == NULL || memcmp(now, L.wcopy, L.wn) == 0) {
        return;
    }
    memcpy(L.wcopy, now, L.wn);
    L.wchanges++;
    if (L.wlogged >= L.cfg.watch_max) {
        return;
    }
    L.wlogged++;
    char text[LINE + 32];
    size_t n = (size_t)snprintf(text, sizeof text, "w %u f=%u t=%llu", (unsigned)(L.wchanges - 1u), (unsigned)L.frame,
                                (unsigned long long)wl_xb_time_ns());
    WlXbThread *self = wl_xb_current();
    n += (size_t)snprintf(text + n, sizeof text - n, " th=%u:%s ", self != NULL ? (unsigned)self->id : 0u,
                          self != NULL && self->name[0] != '\0' ? self->name : "-");
    for (uint32_t i = 0; i < L.wn && n + 3u < sizeof text; i++) {
        n += (size_t)snprintf(text + n, sizeof text - n, "%02x", L.wcopy[i]);
    }
    n += (size_t)snprintf(text + n, sizeof text - n, " from");
#if defined(LS_GLIBC_BACKTRACE)
    void *chain[CHAIN + 1u];
    int got = backtrace(chain, (int)(CHAIN + 1u));
    for (int i = 1; i < got && n + 18u < sizeof text; i++) { // (from this function's caller)
        n += (size_t)snprintf(text + n, sizeof text - n, " %llx", (unsigned long long)(uintptr_t)chain[i]);
    }
#else
    uint32_t chain[CHAIN];
    uint32_t got = wl_platform_backtrace(chain, CHAIN, 0);
    for (uint32_t i = 0; i < got && n + 10u < sizeof text; i++) {
        n += (size_t)snprintf(text + n, sizeof text - n, " %x", (unsigned)chain[i]);
    }
#endif
    WL_LOG_I(TAG, "%s", text);
}

void wl_xb_lockstep_stop(void) {
    if (!L.on) {
        return;
    }
    if (L.wptr != NULL) {
        watch_disarm();
    }
#if defined(WL_XBRT_HAVE_NV2A)
    if (wl_nv2a_words_hook == wl_xb_lockstep_gpu_words) {
        wl_nv2a_words_hook = NULL;
    }
#endif
    ref_close();
    free(L.ph);
    free(L.rh);
    free(L.rs);
    L.ph = L.rh = L.rs = NULL;
    L.on = false;
}

// ---- the frame -----------------------------------------------------------------------------------

void wl_xb_lockstep_frame(uint32_t frame) {
    if (!L.on) {
        return;
    }
    L.frame = frame;
    if (L.cfg.watch_bytes != 0) {
        bool in = in_window(frame);
        if (in && !L.warmed) {
            watch_arm();
        } else if (!in && L.wptr != NULL) {
            watch_disarm();
        }
    }
    if (in_window(frame) || frame % L.cfg.every == 0) {
        point(frame);
    }
    bool due = L.cfg.dump_window && in_window(frame) && R.diverged_at != frame; // (ref_diverged's dump stands)
    for (uint32_t i = 0; i < L.cfg.dump_n && !due; i++) {
        due = L.cfg.dump_frame[i] == frame;
    }
    if (due) {
        dump(frame);
    }
}
