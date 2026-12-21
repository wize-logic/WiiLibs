// SPDX-License-Identifier: MIT
// The console's set-up as text (setup.h).
#include "xbox/runtime/setup.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/runswitch.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/platform.h"
#include "xbox/runtime/lean.h"
#if defined(WL_XBRT_HAVE_NV2A)
#include "xbox/gpu/nv2a_capture.h"
#endif

#define TAG "setup"
#define FIXED_MAX 6144u // the part read once: the video, the switches, the environment
#define NOTES_MAX 12u
#define NOTE_KEY_MAX 16u
#define NOTE_MAX 384u
#define TEXT_MAX 8192u
#define SWITCH_TEXT_MAX 64u // a switch file's text kept at most
#define SWITCH_FILE_MAX 256u // a file of the title folder larger than this is data, not a switch
#define LOG_LINE_MAX 200u

static char g_fixed[FIXED_MAX];
static uint32_t g_fixed_len;
static bool g_inited;
static struct {
    char key[NOTE_KEY_MAX];
    char text[NOTE_MAX];
} g_notes[NOTES_MAX];
static unsigned g_note_count;

#if !defined(__wii__)
extern char **environ;
#endif

static void put(char *out, uint32_t cap, uint32_t *len, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void put(char *out, uint32_t cap, uint32_t *len, const char *fmt, ...) {
    va_list ap;
    int n;

    if (*len + 1u >= cap) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(out + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    // (a line that does not fit is left out whole, not cut)
    if ((uint32_t)n >= cap - *len) {
        out[*len] = '\0';
        return;
    }
    *len += (uint32_t)n;
}

// a switch file's text on one line: line ends as ';', other control bytes as '?', the last ';' dropped
static void one_line(char *dst, size_t cap, const char *src, uint32_t n) {
    size_t o = 0;

    for (uint32_t i = 0; i < n && o + 1u < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[o++] = c == '\n' ? ';' : c == '\r' ? '\0' : c < 0x20u || c > 0x7eu ? '?' : (char)c;
        if (dst[o - 1u] == '\0') {
            o--;
        }
    }
    while (o > 0u && (dst[o - 1u] == ';' || dst[o - 1u] == ' ')) {
        o--;
    }
    dst[o] = '\0';
}

// the switches: the virtual files of the title folder (switch=, file=: runopts.h), then its real small files
static void list_switches(const char *title_dir, char *out, uint32_t cap, uint32_t *len, unsigned *count) {
    size_t dir_len = strlen(title_dir);
    const char *vpath;
    const void *vdata;
    uint32_t vsize;
    char text[SWITCH_TEXT_MAX + 1u];
    WlPlatformDir *dir = NULL;

    for (uint32_t i = 0; wl_platform_fs_virtual_at(i, &vpath, &vdata, &vsize); i++) {
        const char *name = vpath + dir_len + 1u;
        if (strncmp(vpath, title_dir, dir_len) != 0 || vpath[dir_len] != '/' || strchr(name, '/') != NULL) {
            continue;
        }
        one_line(text, sizeof text, vdata, vsize < SWITCH_TEXT_MAX ? vsize : SWITCH_TEXT_MAX);
        put(out, cap, len, "switch %s virtual%s%s\n", name, text[0] != '\0' ? " " : "", text);
        (*count)++;
    }
    if (wl_platform_fs_dir_open(title_dir, &dir) != WL_OK) {
        return;
    }
    for (;;) {
        char name[64], path[WL_FS_PATH_MAX];
        WlPlatformStat st;
        WlPlatformFile *f = NULL;
        uint32_t got = 0;
        char raw[SWITCH_TEXT_MAX];

        if (wl_platform_fs_dir_next(dir, name, sizeof name, &st) != WL_OK) {
            break;
        }
        if (st.is_dir || st.size > SWITCH_FILE_MAX || name[0] == '.') {
            continue;
        }
        if (snprintf(path, sizeof path, "%s/%s", title_dir, name) >= (int)sizeof path ||
            wl_platform_fs_virtual_get(path, NULL, NULL)) {
            continue; // (shadowed by a virtual file of its name: listed above)
        }
        if (st.size != 0u && wl_platform_fs_open(path, WL_FILE_READ, &f) == WL_OK) {
            (void)wl_platform_fs_read_some_at(f, 0, raw, sizeof raw, &got);
            wl_platform_fs_close(f);
        }
        one_line(text, sizeof text, raw, got);
        put(out, cap, len, "switch %s file%s%s\n", name, text[0] != '\0' ? " " : "", text);
        (*count)++;
    }
    wl_platform_fs_dir_close(dir);
}

static void read_fixed(const char *title_dir) {
    WlVideoInfo vi;
    char describe[192];
    uint8_t vfilter[7];
    bool aa = false;
    uint32_t nx = 0, nw = 0;
    unsigned switches = 0;
    uint32_t *len = &g_fixed_len;

    *len = 0;
    g_fixed[0] = '\0';
    put(g_fixed, FIXED_MAX, len, "setup 1\n");
#if defined(__wii__)
    put(g_fixed, FIXED_MAX, len, "platform wii\n");
#else
    put(g_fixed, FIXED_MAX, len, "platform host\n");
#endif
    put(g_fixed, FIXED_MAX, len, "lean %d\n", WL_XB_LEAN ? 1 : 0);
    put(g_fixed, FIXED_MAX, len, "title %s\n", title_dir);
    wl_platform_video_info(&vi);
    wl_platform_video_describe(describe, sizeof describe);
    put(g_fixed, FIXED_MAX, len, "video %s\n", describe[0] != '\0' ? describe : "(not described)");
    put(g_fixed, FIXED_MAX, len, "display %u %u %u %u %d %d\n", (unsigned)vi.fb_width, (unsigned)vi.efb_height,
        (unsigned)vi.xfb_height, (unsigned)vi.refresh_mhz, vi.progressive ? 1 : 0, vi.pal ? 1 : 0);
    put(g_fixed, FIXED_MAX, len, "aspect %s\n", vi.widescreen ? "16:9" : "4:3");
    put(g_fixed, FIXED_MAX, len, "widescreen %s\n", !vi.widescreen ? "none" : vi.pillarbox ? "pillarbox" : "stretch");
    put(g_fixed, FIXED_MAX, len, "picture %u %u %u\n", (unsigned)vi.picture_x,
        (unsigned)(vi.picture_width != 0u ? vi.picture_width : vi.fb_width), (unsigned)vi.fb_width);
    if (wl_gx_target_picture(&nx, &nw)) {
        put(g_fixed, FIXED_MAX, len, "narrow %u %u\n", (unsigned)nx, (unsigned)nw);
    } else {
        put(g_fixed, FIXED_MAX, len, "narrow none\n");
    }
    wl_platform_video_copy_filter(vfilter, &aa);
    put(g_fixed, FIXED_MAX, len, "tv_filter %u,%u,%u,%u,%u,%u,%u %d\n", vfilter[0], vfilter[1], vfilter[2], vfilter[3],
        vfilter[4], vfilter[5], vfilter[6], aa ? 1 : 0);
    list_switches(title_dir, g_fixed, FIXED_MAX, len, &switches);
#if !defined(__wii__)
    for (char **e = environ; e != NULL && *e != NULL; e++) {
        if (strncmp(*e, "WL_XB_", 6) == 0 && strlen(*e) < 200u) {
            put(g_fixed, FIXED_MAX, len, "env %s\n", *e);
        }
    }
#endif
}

void wl_xb_setup_note(const char *key, const char *fmt, ...) {
    va_list ap;
    unsigned i;

    if (key == NULL || fmt == NULL || strlen(key) >= NOTE_KEY_MAX) {
        return;
    }
    i = 0;
    while (i < g_note_count && strcmp(g_notes[i].key, key) != 0) {
        i++;
    }
    if (i == NOTES_MAX) {
        WL_LOG_W(TAG, "no room for the note %s", key);
        return;
    }
    snprintf(g_notes[i].key, sizeof g_notes[i].key, "%s", key);
    va_start(ap, fmt);
    vsnprintf(g_notes[i].text, sizeof g_notes[i].text, fmt, ap);
    va_end(ap);
    for (char *c = g_notes[i].text; *c != '\0'; c++) {
        *c = *c == '\n' ? ' ' : *c;
    }
    if (i == g_note_count) {
        g_note_count++;
    }
}

uint32_t wl_xb_setup_text(char *out, uint32_t cap) {
    uint32_t len = 0;
    char names[WL_RUNSWITCH_MAX * WL_RUNSWITCH_NAME_MAX];

    if (out == NULL || cap == 0u) {
        return 0;
    }
    out[0] = '\0';
    for (const char *p = g_fixed; *p != '\0';) {
        const char *eol = strchr(p, '\n');
        size_t n = eol != NULL ? (size_t)(eol - p) + 1u : strlen(p);
        if (len + n >= cap) {
            break; // (whole lines only)
        }
        memcpy(out + len, p, n);
        len += (uint32_t)n;
        out[len] = '\0';
        p += n;
    }
    for (unsigned i = 0; i < g_note_count; i++) {
        put(out, cap, &len, "%s %s\n", g_notes[i].key, g_notes[i].text);
    }
    (void)wl_runswitch_names(names, sizeof names);
    for (char *p = names; *p != '\0';) {
        char *end = strchr(p, ' ');
        bool on = false;
        if (end != NULL) {
            *end = '\0';
        }
        if (wl_runswitch_get(p, &on) == WL_OK) {
            put(out, cap, &len, "runswitch %s %s\n", p, on ? "on" : "off");
        }
        if (end == NULL) {
            break;
        }
        p = end + 1;
    }
    return len;
}

#if defined(WL_XBRT_HAVE_NV2A)
static uint32_t capture_source(void *user, char *out, uint32_t cap) {
    (void)user;
    return wl_xb_setup_text(out, cap);
}
#endif

// the text in the log: each line as "setup: <line>", the switches several to a line
static void log_text(const char *text) {
    char line[LOG_LINE_MAX + 64u];
    size_t used = 0;
    unsigned switches = 0;

    line[0] = '\0';
    for (const char *p = text; *p != '\0';) {
        const char *eol = strchr(p, '\n');
        size_t n = eol != NULL ? (size_t)(eol - p) : strlen(p);
        if (n > 7u && strncmp(p, "switch ", 7) == 0) {
            // ("switch NAME ORIGIN TEXT" as NAME[=TEXT], a "v" before a virtual one's)
            const char *name = p + 7, *sp = memchr(name, ' ', n - 7u);
            size_t name_len = sp != NULL ? (size_t)(sp - name) : n - 7u;
            const char *rest = sp != NULL ? sp + 1 : name + name_len;
            size_t rest_len = (size_t)(p + n - rest);
            const char *tx = memchr(rest, ' ', rest_len);
            bool virt = rest_len >= 7u && strncmp(rest, "virtual", 7) == 0;
            int w;
            if (used > LOG_LINE_MAX) {
                WL_LOG_I(TAG, "switches:%s", line);
                used = 0;
            }
            w = snprintf(line + used, sizeof line - used, " %s%.*s%s%.*s", virt ? "v:" : "", (int)name_len, name,
                         tx != NULL ? "=" : "", tx != NULL ? (int)(p + n - tx - 1) : 0, tx != NULL ? tx + 1 : "");
            used = w > 0 && (size_t)w < sizeof line - used ? used + (size_t)w : used;
            switches++;
        } else if (n > 0u) {
            WL_LOG_I(TAG, "%.*s", (int)n, p);
        }
        p += n + (eol != NULL ? 1u : 0u);
    }
    if (used > 0u) {
        WL_LOG_I(TAG, "switches:%s", line);
    }
    WL_LOG_I(TAG, "%u switches of the title folder (v: given by switch= or file=); each capture carries this "
                  "set-up, each set and stream has it beside it (<name>_setup.txt)", switches);
}

void wl_xb_setup_init(const char *title_dir) {
    char *text;

    read_fixed(title_dir != NULL ? title_dir : "");
    g_inited = true;
#if defined(WL_XBRT_HAVE_NV2A)
    wl_nv2a_capture_setup_source(capture_source, NULL);
#endif
    text = malloc(TEXT_MAX);
    if (text != NULL) {
        (void)wl_xb_setup_text(text, TEXT_MAX);
        log_text(text);
        free(text);
    }
}

bool wl_xb_setup_write_beside(const char *path) {
    char out[WL_FS_PATH_MAX];
    const char *slash, *dot;
    size_t stem;
    char *text;
    uint32_t len;
    WlLogStream *s;
    WlResult r;

    if (!g_inited || path == NULL) {
        return false;
    }
    slash = strrchr(path, '/');
    dot = strrchr(path, '.');
    stem = dot != NULL && (slash == NULL || dot > slash) ? (size_t)(dot - path) : strlen(path);
    if (snprintf(out, sizeof out, "%.*s_setup.txt", (int)stem, path) >= (int)sizeof out) {
        return false;
    }
    text = malloc(TEXT_MAX);
    if (text == NULL) {
        return false;
    }
    len = wl_xb_setup_text(text, TEXT_MAX);
    s = wl_platform_log_stream_open(out);
    r = s != NULL ? wl_platform_log_stream_write(s, text, len) : WL_ERR_IO;
    wl_platform_log_stream_close(s);
    free(text);
    if (r != WL_OK) {
        WL_LOG_W(TAG, "%s: not written (%s)", out, wl_result_name(r));
    }
    return r == WL_OK;
}

bool wl_xb_setup_write(const char *dir, const char *name) {
    char path[WL_FS_PATH_MAX];

    if (dir == NULL || name == NULL || snprintf(path, sizeof path, "%s/%s.x", dir, name) >= (int)sizeof path) {
        return false;
    }
    return wl_xb_setup_write_beside(path);
}
