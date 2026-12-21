// SPDX-License-Identifier: MIT
// Booting a recompiled title (boot.h). The calling host thread does the set-up holding the guest
// lock as the "boot" thread, starts the entry point as a guest thread of its own (each guest
// thread has a large host stack: recompiled frames are C frames), gives the lock up and waits.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__wii__)
#include <malloc.h>
#endif

#include "wl/base/endian.h"
#include "wl/platform/fpcatch.h"
#include "wl/platform/fpowner.h"
#include "wl/platform/fs.h"
#include "wl/platform/heap_sites.h"
#include "wl/platform/mem.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/memfast.h"
#include "wl/platform/net_stream.h"
#include "wl/platform/platform.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/hwcount.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/profile_arm.h"
#include "wl/platform/sdk_ogc.h"
#include "wl/platform/tex_trace.h"
#include "xbox/gpu/nv2a_drawwatch.h"
#include "xbox/gpu/nv2a_flight.h"
#include "xbox/gpu/nv2a_gx.h"
#include "xbox/kernel/xboxkrnl.h"
#include "xbox/runtime/detmath.h"
#include "xbox/runtime/gxfifo.h"
#include "xbox/runtime/bench.h"
#include "xbox/runtime/boot.h"
#include "xbox/d3d8/guest.h"
#include "xbox/runtime/devices.h"
#include "xbox/runtime/fpselftest.h"
#include "xbox/runtime/dsi_plan.h"
#include "wl/platform/gx_target.h"
#include "xbox/runtime/frame_loan.h"
#include "xbox/runtime/input.h"
#include "xbox/runtime/fps.h"
#include "xbox/runtime/fpest.h"
#include "xbox/runtime/fpstate.h"
#include "xbox/runtime/irq.h"
#include "xbox/runtime/lean.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/mmio.h"
#include "xbox/runtime/play.h"
#include "xbox/runtime/shotkey.h"
#include "xbox/runtime/flightvideo.h"
#include "xbox/runtime/runopts.h"
#include "xbox/runtime/setup.h"
#include "xbox/runtime/thread.h"
#include "xbox/runtime/xbe.h"

#define TAG "xbboot"
#define HEAD_BYTES 0x1000u

void wl_xb_title_config_default(WlXbTitleConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->xbe_name = "default.xbe";
    cfg->ram_mb = 64;
    // the host side: caches, buffers, render targets (9 MB: the census's exact high-water mark, "peak
    // +N KB", was 6.7 MB in a real-Wii run of a10's opening, shots included, and 6.7-6.8 MB on the
    // host in a10, b30 and four level loads; 2 MB stay over it for levels not measured, more render
    // targets, fragmentation and the freeze profile's 320 KB; the rest goes to the guest's frames), and the GX
    // textures converted from the guest's in an arena of their own (18 MB, the vertex arrays' 1 MB in its end: a10's opening
    // draws up to 14.2 MB of them in a frame; an arena too small for a frame's textures keeps them
    // smaller, or refuses them and the draws lose them; 18 rather than 15 holds b30's textures, whose
    // guest pages then give their frames back first: half the card reads, frames 3 MB fewer)
    cfg->keep_free_bytes = 9u << 20;
    // 5 of those 9 MB lent to the guest's frames while the host side does not use them (a10's
    // opening on the card: the heap's exact peak +6.7 MB, its idle use about 1.2 MB under that), and
    // given back, 256 KB at a time, when an allocation would fail (frame_loan.h)
    cfg->loan_bytes = 5u << 20;
    cfg->texture_bytes = 18u << 20;
    cfg->htab_bytes = 256u << 10;
}

// The sampling profiler, armed by profile.txt in the title's folder (profile_arm.h): a profile
// begins once the title has run `after` seconds; the dumps go beside the control file.
static WlProfileArm g_profile_arm;
static uint64_t g_boot_us;

// `do profile <note>` in a play script begins a run where the script stands (one bundled script
// profiles each of its scenes): with `after 0` a run waits for the step alone; with an `after`
// the step is one more way to begin. The step's note heads the dump. (The watcher's thread reads
// what the script's thread wrote: the count is the fence.)
static uint32_t g_profile_asked, g_profile_taken;
static char g_profile_note[WL_PROFILE_ARM_NOTE_SIZE];

static WlResult action_profile(void *user, const char *arg) {
    (void)user;
    snprintf(g_profile_note, sizeof g_profile_note, "%s", arg != NULL ? arg : "");
    __atomic_store_n(&g_profile_asked, g_profile_asked + 1u, __ATOMIC_RELEASE);
    return WL_OK;
}

static bool profile_ready(void *user, const WlProfileArmSettings *s, uint32_t run, char *note, size_t size) {
    (void)user;
    uint64_t up_s = (wl_platform_time_us() - g_boot_us) / 1000000u;
    uint32_t asked = __atomic_load_n(&g_profile_asked, __ATOMIC_ACQUIRE);
    if (asked != g_profile_taken) {
        g_profile_taken = asked;
        snprintf(note, size, "uptime %u s %s", (unsigned)up_s, g_profile_note);
        return true;
    }
    if (s->after == 0 || up_s < (uint64_t)s->after + (uint64_t)run * s->seconds) {
        return false;
    }
    snprintf(note, size, "uptime %u s", (unsigned)up_s);
    return true;
}

static void profile_issue(void *user, WlProfileArmIssue issue, const char *key, uint32_t line) {
    (void)user;
    WL_LOG_W(TAG, "profile.txt line %u: %s %s", (unsigned)line,
             issue == WL_PROFILE_ARM_UNKNOWN_KEY ? "no such setting" : "no number for", key);
}

static void profile_arm(const char *folder) {
    // the sampler samples every period it missed, a burst at one PC after interrupts were off
    // ("profileburst": as before; profile.h, wl_profile_missed)
    char burst[WL_FS_PATH_MAX];
    snprintf(burst, sizeof burst, "%s/profileburst", folder);
    if (wl_platform_fs_exists(burst)) {
        wl_profile_set_burst(true);
        WL_LOG_I(TAG, "profile: missed sampling periods sampled too (profileburst)");
    }
#if !defined(__wii__)
    // (the host names the title folder "sd:/<path>", which the arming's stdio cannot open; "sd:/" is "/" there)
    if (strncmp(folder, "sd:/", 4) == 0) {
        folder += 3;
    }
#endif
    (void)wl_hwcount_arm(folder); // hwcount.txt (not found: not armed)
    (void)wl_xb_play_register_action("profile", action_profile, NULL); // (counts even when not armed)
    WlProfileArmConfig config;
    if (wl_profile_arm_config_load(&config, folder, profile_issue, NULL) != WL_OK) {
        return;
    }
    config.hooks.ready = profile_ready;
    // (each dump named with the run's, <run>_profile<N>.txt: play.h, wl_xb_play_run_name; without it an SD card's apps all wrote
    // profile1-3.txt, and the later apps' overwrote the earlier)
    snprintf(config.prefix, sizeof config.prefix, "%s", wl_xb_play_run_prefix());
    wl_profile_arm_launch(&g_profile_arm, &config);
}

static void input_vblank(void *user) {
    (void)user;
    wl_xb_input_frame();
}

static WlResult read_file(void *user, uint32_t offset, void *dst, uint32_t n) {
    return wl_platform_fs_read_at(user, offset, dst, n);
}

// The title config's XBE patches (xbox/tools/xbox_recomp.py writes the table into the title's own
// code; weak, so a runtime built without one links): the code was lifted from the patched bytes,
// and the loaded image gets the same, each checked against what it replaces.
typedef struct {
    uint32_t va, bytes;
    const uint8_t *from, *to;
} WlXbTitlePatch;
extern const WlXbTitlePatch wl_xb_title_patches[] __attribute__((weak));
extern const uint32_t wl_xb_title_patch_count __attribute__((weak));

static void apply_title_patches(void) {
    // (the count's address alone: GCC holds an array's address non-null even when weak)
    const uint32_t *count = &wl_xb_title_patch_count;
    __asm__("" : "+r"(count)); // not folded: weak, so it may be null
    if (count == NULL) {
        return;
    }
    for (uint32_t i = 0; i < wl_xb_title_patch_count; i++) {
        const WlXbTitlePatch *p = &wl_xb_title_patches[i];
        uint8_t now[64];
        if (p->bytes == 0 || p->bytes > sizeof now || !wl_xb_range_ok(p->va, p->bytes)) {
            WL_LOG_E(TAG, "patch %u at 0x%08x: bad size or address, skipped", (unsigned)i, (unsigned)p->va);
            continue;
        }
        wl_xb_copy_out(now, p->va, p->bytes);
        if (memcmp(now, p->from, p->bytes) != 0) {
            WL_LOG_E(TAG, "patch %u at 0x%08x: the image does not have the expected bytes, skipped",
                     (unsigned)i, (unsigned)p->va);
            continue;
        }
        wl_xb_copy_in(p->va, p->to, p->bytes);
    }
    if (wl_xb_title_patch_count != 0) {
        WL_LOG_I(TAG, "%u title patches applied", (unsigned)wl_xb_title_patch_count);
    }
}

#if defined(__wii__)
// The largest page-aligned block memalign gives now, of at least 1 MB: tried down from `room` (the
// heap's figure for the piece sbrk can still take, less what newlib adds to a request) in 64 KB
// steps; room 0 (not known): from 64 MB down in 1 MB steps.
static void *largest_block(size_t room, uint32_t *bytes) {
    const uint32_t margin = 64u << 10;
    uint32_t step = room != 0 ? 64u << 10 : 1u << 20;
    uint32_t t = 64u << 20;
    if (room != 0) {
        t = room < (1u << 20) + margin ? 0 : room - margin < t ? (uint32_t)(room - margin) & ~(step - 1u) : t;
    }
    for (; t >= (1u << 20); t -= step) {
        void *p = memalign(WL_XB_PAGE, t);
        if (p != NULL) {
            *bytes = t;
            return p;
        }
    }
    *bytes = 0;
    return NULL;
}
#endif

// targetverify's findings named (gx_target.h, wl_gx_target_set_describer): the textures' arena and the block the heap
// lent as guest frames (frame_loan.h: given back from its end, so that its pages become the heap's while the paging
// may still have used them), each with the offset in it
static uintptr_t g_tex_lo, g_tex_hi, g_loan_lo, g_loan_hi;

static size_t describe_memory(void *user, uintptr_t a, char *out, size_t size) {
    int n = 0;
    (void)user;
    if (a >= g_tex_lo && a < g_tex_hi) {
        n = snprintf(out, size, "in the textures' arena %08x-%08x at +%x", (unsigned)g_tex_lo, (unsigned)g_tex_hi,
                     (unsigned)(a - g_tex_lo));
    } else if (a >= g_loan_lo && a < g_loan_hi) {
        n = snprintf(out, size, "in the block the heap lent as guest frames, %08x-%08x: frame %u of it, +%03x (given "
                     "back to the heap from its end)",
                     (unsigned)g_loan_lo, (unsigned)g_loan_hi, (unsigned)((a - g_loan_lo) / WL_XB_PAGE),
                     (unsigned)(a & (WL_XB_PAGE - 1u)));
    }
    return n < 0 ? 0u : (size_t)n < size ? (size_t)n : size - 1u;
}

// The heap's lent frames (frame_loan.h): the block (the Wii) and the frames it still lends.
#if defined(__wii__)
static void *g_loan_block;
#endif
static uint32_t g_loan_left;
// a file "bigstacks" in the title's folder: the host stacks of before 2026-10-18 (256 KB, not 128)
static bool g_big_stacks;

// The loan now lends `left` frames: the rest of it is the heap's again.
static void loan_give(void *user, uint32_t left) {
    (void)user;
    uint32_t bytes = (g_loan_left - left) * WL_XB_PAGE;
    g_loan_left = left;
#if defined(__wii__)
    if (left == 0) {
        free(g_loan_block);
        g_loan_block = NULL;
    } else {
        void *q = realloc(g_loan_block, left * WL_XB_PAGE); // a shrink: in place, its tail freed
        if (q != g_loan_block) {
            WL_LOG_E(TAG, "guest frames: the heap moved the loan's block (%p -> %p)", g_loan_block, q);
        }
    }
    wl_xb_backend_frames_given(bytes);
#else
    (void)wl_platform_heap_cap_add(bytes);
#endif
    WlXbLoanStats ls;
    wl_xb_loan_stats(&ls);
    WL_LOG_I(TAG, "guest frames: %u KB given back to the heap (%u KB still lent; PTEs still mapping them: %u)",
             (unsigned)(bytes >> 10), (unsigned)(left * (WL_XB_PAGE >> 10)), (unsigned)ls.mapped);
}

// The vertex arrays' arena in KB (gpu_options' notes: "vcache", "novcache", WL_XB_VCACHE_KB).
static uint32_t vcache_kb_of(const WlXbTitleConfig *cfg) {
    char flag[WL_FS_PATH_MAX];
    uint32_t vcache_kb = 1024u;
    WlPlatformFile *vf = NULL;
    snprintf(flag, sizeof flag, "%s/vcache", cfg->title_dir);
    if (wl_platform_fs_open(flag, WL_FILE_READ, &vf) == WL_OK) {
        char text[16];
        uint32_t got = 0;

        wl_platform_fs_read_some_at(vf, 0, text, sizeof text - 1u, &got);
        wl_platform_fs_close(vf);
        text[got] = '\0';
        vcache_kb = (uint32_t)strtoul(text, NULL, 10);
        vcache_kb = vcache_kb != 0 ? vcache_kb : 1024u;
    }
    snprintf(flag, sizeof flag, "%s/novcache", cfg->title_dir);
    if (wl_platform_fs_exists(flag)) {
        vcache_kb = 0;
    }
#if !defined(__wii__)
    const char *kb = getenv("WL_XB_VCACHE_KB");
    if (kb != NULL && kb[0] != '\0') { // (set and empty: the default)
        vcache_kb = (uint32_t)strtoul(kb, NULL, 10);
    }
#endif
    return vcache_kb;
}

// A memory-layout switch: an empty file in the title's folder (title_flag), or on the host its
// variable set (and not "0").
static bool title_flag(const WlXbTitleConfig *cfg, const char *name, uint32_t *value);
#if defined(__wii__)
// (wl/platform/heap_overflow.h; weak: a program linked without the heap's wrap has no keep)
void wl_heap_overflow_keep_set(bool on) __attribute__((weak));
#endif
// xbox/d3d8's replacement (guest.h), weak: a title linked without the match's glue has neither
extern const WlD3d8Binding wl_d3d8_binding __attribute__((weak));
int wl_d3d8_guest_enable(const WlD3d8Binding *binding) __attribute__((weak));
int wl_d3d8_guest_prepare(const WlD3d8Binding *binding, void *arena, uint32_t arena_bytes) __attribute__((weak));
void wl_d3d8_guest_retire_old(void) __attribute__((weak)); // ("d3d8retireold", WL_XB_D3D8RETIREOLD)
void wl_d3d8_guest_same_address(void) __attribute__((weak)); // ("d3d8sameaddr", WL_XB_D3D8SAMEADDR)
void wl_d3d8_guest_vblank_old(void) __attribute__((weak)); // ("d3d8vblankold", WL_XB_D3D8VBLANKOLD)
void wl_d3d8_guest_event_hook(int32_t (*set_event)(uint32_t ev)) __attribute__((weak));
void wl_d3d8_guest_fetch_old(void) __attribute__((weak)); // ("d3d8fetchold", WL_XB_D3D8FETCHOLD)
void wl_d3d8_guest_state_old(void) __attribute__((weak)); // ("d3d8stateold", WL_XB_D3D8STATEOLD)
void wl_d3d8_guest_state2_old(void) __attribute__((weak)); // ("d3d8state2old", WL_XB_D3D8STATE2OLD)
void wl_d3d8_guest_vsh_old(void) __attribute__((weak)); // ("d3d8vshold", WL_XB_D3D8VSHOLD)
void wl_d3d8_guest_batch_old(void) __attribute__((weak)); // ("d3d8batchold", WL_XB_D3D8BATCHOLD)
void wl_d3d8_guest_draw_old(void) __attribute__((weak)); // ("d3d8drawold", WL_XB_D3D8DRAWOLD)
void wl_d3d8_guest_vsh2_old(void) __attribute__((weak)); // ("d3d8vsh2old", WL_XB_D3D8VSH2OLD)
void wl_d3d8_guest_vbcache(uint32_t kb) __attribute__((weak)); // ("d3d8vbcacheold", "d3d8vbcachekb")
void wl_d3d8_guest_vertex_arena(void *arena, uint32_t bytes) __attribute__((weak));
void wl_d3d8_guest_skin_old(void) __attribute__((weak)); // ("d3d8skinold", WL_XB_D3D8SKINOLD)
void wl_d3d8_guest_overlap_old(void) __attribute__((weak)); // ("d3d8overlapold", WL_XB_D3D8OVERLAPOLD)
void wl_d3d8_guest_combine2_old(void) __attribute__((weak)); // ("d3d8combine2old", WL_XB_D3D8COMBINE2OLD)
void wl_d3d8_guest_drawself_old(void) __attribute__((weak)); // ("d3d8drawselfold", WL_XB_D3D8DRAWSELFOLD)
void wl_d3d8_guest_vsh3_old(void) __attribute__((weak)); // ("d3d8vsh3old", WL_XB_D3D8VSH3OLD)
void wl_d3d8_guest_sync_old(void) __attribute__((weak)); // ("d3d8syncold", WL_XB_D3D8SYNCOLD)
void wl_d3d8_guest_skintex_old(void) __attribute__((weak)); // ("d3d8skintexold", WL_XB_D3D8SKINTEXOLD)
void wl_d3d8_guest_psh3_old(void) __attribute__((weak)); // ("d3d8psh3old", WL_XB_D3D8PSH3OLD)
void wl_d3d8_guest_light_old(void) __attribute__((weak)); // ("d3d8lightold", WL_XB_D3D8LIGHTOLD)
void wl_d3d8_guest_glue2_old(void) __attribute__((weak)); // ("d3d8glue2old", WL_XB_D3D8GLUE2OLD)
void wl_d3d8_guest_fetchcache(uint32_t kb) __attribute__((weak)); // ("d3d8fetchcacheold", "d3d8fetchcachekb")
void wl_d3d8_guest_ffpath_old(void) __attribute__((weak)); // ("d3d8ffold", WL_XB_D3D8FFOLD)
void wl_d3d8_guest_plan_old(void) __attribute__((weak)); // ("d3d8planold", WL_XB_D3D8PLANOLD)
void wl_d3d8_guest_texmem_old(void) __attribute__((weak)); // ("d3d8texmemold", WL_XB_D3D8TEXMEMOLD)
void wl_d3d8_guest_approxenv_old(void) __attribute__((weak)); // ("d3d8approxenvold", WL_XB_D3D8APPROXENVOLD)
void wl_d3d8_guest_approxskin_old(void) __attribute__((weak)); // ("d3d8approxskinold", WL_XB_D3D8APPROXSKINOLD)
void wl_d3d8_guest_spheremap_old(void) __attribute__((weak)); // ("d3d8spheremapold", WL_XB_D3D8SPHEREMAPOLD)
void wl_d3d8_guest_particles_old(void) __attribute__((weak)); // ("d3d8particlesold", WL_XB_D3D8PARTICLESOLD)
void wl_d3d8_guest_skinkeys_old(void) __attribute__((weak)); // ("d3d8skinkeysold", WL_XB_D3D8SKINKEYSOLD)
void wl_d3d8_guest_skinrest_old(void) __attribute__((weak)); // ("d3d8skinrestold", WL_XB_D3D8SKINRESTOLD)
void wl_d3d8_guest_litplan_old(void) __attribute__((weak)); // ("d3d8litplanold", WL_XB_D3D8LITPLANOLD)
void wl_d3d8_guest_drawoh2_old(void) __attribute__((weak)); // ("d3d8drawoh2old", WL_XB_D3D8DRAWOH2OLD)
void wl_d3d8_guest_vbmem_old(void) __attribute__((weak)); // ("d3d8vbmemold", WL_XB_D3D8VBMEMOLD)
void wl_d3d8_guest_rigidskin_old(void) __attribute__((weak)); // ("d3d8rigidskinold", WL_XB_D3D8RIGIDSKINOLD)
void wl_d3d8_guest_skinarrays_old(void) __attribute__((weak)); // ("d3d8skinarraysold", WL_XB_D3D8SKINARRAYSOLD)
void wl_d3d8_guest_combine3_old(void) __attribute__((weak)); // ("d3d8combine3old", WL_XB_D3D8COMBINE3OLD)
void wl_d3d8_guest_fetch3_old(void) __attribute__((weak)); // ("d3d8fetch3old", WL_XB_D3D8FETCH3OLD)
void wl_d3d8_guest_planmemo_old(void) __attribute__((weak)); // ("d3d8planmemoold", WL_XB_D3D8PLANMEMOOLD)
void wl_d3d8_guest_glue3_old(void) __attribute__((weak)); // ("d3d8glue3old", WL_XB_D3D8GLUE3OLD)
void wl_d3d8_guest_dlist_old(void) __attribute__((weak)); // ("d3d8dlistold", WL_XB_D3D8DLISTOLD)
void wl_d3d8_guest_psq_old(void) __attribute__((weak)); // ("d3d8psqold", WL_XB_D3D8PSQOLD)
void wl_d3d8_guest_vtx2_old(void) __attribute__((weak)); // ("d3d8vtx2old", WL_XB_D3D8VTX2OLD)
void wl_d3d8_guest_fetchexp_old(void) __attribute__((weak)); // ("d3d8fetchexpold", WL_XB_D3D8FETCHEXPOLD)
void wl_d3d8_guest_slice_old(void) __attribute__((weak)); // ("d3d8sliceold", WL_XB_D3D8SLICEOLD)
void wl_d3d8_guest_drawoh3_old(void) __attribute__((weak)); // ("d3d8drawoh3old", WL_XB_D3D8DRAWOH3OLD)
void wl_d3d8_guest_watchask_old(void) __attribute__((weak)); // ("d3d8watchaskold", WL_XB_D3D8WATCHASKOLD)
void wl_d3d8_guest_ffcolor_old(void) __attribute__((weak)); // ("d3d8ffcolorold", WL_XB_D3D8FFCOLOROLD)
void wl_d3d8_guest_evictroom_old(void) __attribute__((weak)); // ("d3d8evictroomold", WL_XB_D3D8EVICTROOMOLD)
void wl_d3d8_guest_pv3_old(void) __attribute__((weak)); // ("d3d8pv3old", WL_XB_D3D8PV3OLD)
void wl_d3d8_guest_modes_old(void) __attribute__((weak)); // ("d3d8modesold", WL_XB_D3D8MODESOLD)
void wl_d3d8_guest_push_old(void) __attribute__((weak)); // ("d3d8pushold", WL_XB_D3D8PUSHOLD)
void wl_d3d8_guest_sb_old(void) __attribute__((weak)); // ("d3d8sbold", WL_XB_D3D8SBOLD)
void wl_d3d8_guest_stencil2_old(void) __attribute__((weak)); // ("d3d8stencil2old", WL_XB_D3D8STENCIL2OLD)
void wl_d3d8_guest_sb_lights_old(void) __attribute__((weak)); // ("d3d8sblightsold", WL_XB_D3D8SBLIGHTSOLD)
void wl_d3d8_guest_vbroom_old(void) __attribute__((weak)); // ("d3d8vbroomold", WL_XB_D3D8VBROOMOLD)
void wl_d3d8_guest_modes_old(void) __attribute__((weak)); // ("d3d8modesold", WL_XB_D3D8MODESOLD)
void wl_d3d8_guest_stencilcount_old(void) __attribute__((weak)); // ("d3d8stencilcountold", WL_XB_D3D8STENCILCOUNTOLD)
void wl_d3d8_guest_modes_old(void) __attribute__((weak)); // ("d3d8modesold", WL_XB_D3D8MODESOLD)
void wl_d3d8_guest_watchask_old(void) __attribute__((weak)); // ("d3d8watchaskold", WL_XB_D3D8WATCHASKOLD)
void wl_d3d8_guest_nulltex_old(void) __attribute__((weak)); // ("d3d8nulltexold", WL_XB_D3D8NULLTEXOLD)
void wl_d3d8_guest_parkwhole_old(void) __attribute__((weak)); // ("d3d8parkwholeold", WL_XB_D3D8PARKWHOLEOLD)
void wl_d3d8_guest_efbtarget_old(void) __attribute__((weak)); // ("d3d8efbtargetold", WL_XB_D3D8EFBTARGETOLD)
void wl_d3d8_guest_destroy_old(void) __attribute__((weak)); // ("d3d8destroyold", WL_XB_D3D8DESTROYOLD)
void wl_d3d8_guest_rtview_old(void) __attribute__((weak)); // ("d3d8rtviewold", WL_XB_D3D8RTVIEWOLD)
void wl_d3d8_guest_glue4_old(void) __attribute__((weak)); // ("d3d8glue4old", WL_XB_D3D8GLUE4OLD)
void wl_d3d8_guest_pb_old(void) __attribute__((weak)); // ("d3d8pbold", WL_XB_D3D8PBOLD)
void wl_d3d8_guest_ltcgsync_old(void) __attribute__((weak)); // ("d3d8ltcgsyncold", WL_XB_D3D8LTCGSYNCOLD)
void wl_d3d8_guest_stencilcount2_old(void) __attribute__((weak)); // ("d3d8stencilcount2old", WL_XB_D3D8STENCILCOUNT2OLD)
void wl_d3d8_guest_sphere2_old(void) __attribute__((weak)); // ("d3d8sphere2old", WL_XB_D3D8SPHERE2OLD)
void wl_d3d8_guest_skin3_old(void) __attribute__((weak)); // ("d3d8skin3old", WL_XB_D3D8SKIN3OLD)
void wl_d3d8_guest_draw4_old(void) __attribute__((weak)); // ("d3d8draw4old", WL_XB_D3D8DRAW4OLD)
void wl_d3d8_guest_copyrects_old(void) __attribute__((weak)); // ("d3d8copyrectsold", WL_XB_D3D8COPYRECTSOLD)
void wl_d3d8_guest_pshandle_old(void) __attribute__((weak)); // ("d3d8pshandleold", WL_XB_D3D8PSHANDLEOLD)
void wl_d3d8_guest_ltcgview_old(void) __attribute__((weak)); // ("d3d8ltcgviewold", WL_XB_D3D8LTCGVIEWOLD)
void wl_d3d8_guest_targets16_old(void) __attribute__((weak)); // ("d3d8targets16old", WL_XB_D3D8TARGETS16OLD)
void wl_d3d8_guest_ltcgmat_old(void) __attribute__((weak)); // ("d3d8ltcgmatold", WL_XB_D3D8LTCGMATOLD)
void wl_d3d8_guest_stencilclear_old(void) __attribute__((weak)); // ("d3d8stencilclearold", WL_XB_D3D8STENCILCLEAROLD)
void wl_d3d8_guest_plan3_old(void) __attribute__((weak)); // ("d3d8plan3old", WL_XB_D3D8PLAN3OLD)
void wl_d3d8_guest_texbind_old(void) __attribute__((weak)); // ("d3d8texbindold", WL_XB_D3D8TEXBINDOLD)
void wl_d3d8_guest_targetreload_old(void) __attribute__((weak)); // ("d3d8targetreloadold", WL_XB_D3D8TARGETRELOADOLD)
void wl_d3d8_guest_gxmat_old(void) __attribute__((weak)); // ("d3d8gxmatold", WL_XB_D3D8GXMATOLD)
void wl_d3d8_guest_skin4_old(void) __attribute__((weak)); // ("d3d8skin4old", WL_XB_D3D8SKIN4OLD)
void wl_d3d8_guest_tev2_old(void) __attribute__((weak)); // ("d3d8tev2old", WL_XB_D3D8TEV2OLD)
void wl_d3d8_guest_words2_old(void) __attribute__((weak)); // ("d3d8words2old", WL_XB_D3D8WORDS2OLD)
static bool host_switch(const char *env) {
#if !defined(__wii__)
    const char *v = getenv(env);
    return v != NULL && v[0] != '\0' && v[0] != '0';
#else
    (void)env;
    return false;
#endif
}

// The vertex arrays' arena guest_memory had in MEM1 ("vcachemem2": none, the end of the textures'
// arena as before), for gpu_options.
static void *g_vcache_block;
static uint32_t g_vcache_block_bytes;

// Where the hottest tables went (one line, the card's): MEM1 or MEM2 by address on the Wii. The
// tables' block keeps what they took (a shrink: in place, its tail the heap's again).
static const char *memory_of(const void *p) {
#if defined(__wii__)
    uintptr_t a = (uintptr_t)p;
    return p == NULL ? "the heap" : a >= 0x80000000u && a < 0x81800000u ? "MEM1" : a >= 0x90000000u && a < 0x94000000u ? "MEM2" : "?";
#else
    return p == NULL ? "the heap" : "the host's memory";
#endif
}

static void placement_status(const WlXbMemConfig *mc, uint8_t *block, uint32_t block_bytes, uint32_t htab_part) {
    uint32_t in = 0, outside = 0;
    wl_xb_mem_tables_used(&in, &outside);
#if defined(__wii__)
    uint32_t keep = htab_part + ((in + 31u) & ~31u);
    if (block != NULL && keep + (64u << 10) <= block_bytes) {
        uintptr_t was = (uintptr_t)block;
        void *q = realloc(block, keep); // a shrink: in place, its tail freed
        if ((uintptr_t)q != was) {
            WL_LOG_E(TAG, "memory placement: the heap moved the tables' block (0x%08x -> %p)", (unsigned)was, q);
        } else {
            block_bytes = keep;
        }
    }
#else
    (void)htab_part;
#endif
    WL_LOG_I(TAG, "memory placement: page table %u KB in %s (%p); guest tables %u KB in %s (%p), %u KB of the heap "
             "beside, block %u KB; vertex arena %u KB in %s (%p)%s%s; the textures' arena %u KB in %s (%p)",
             (unsigned)(mc->htab_bytes >> 10), memory_of(mc->htab_block), mc->htab_block, (unsigned)(in >> 10),
             memory_of(block), mc->tables_arena != NULL ? (void *)mc->tables_arena : (void *)block, // (after the page table)
             (unsigned)(outside >> 10), (unsigned)(block_bytes >> 10),
             (unsigned)(g_vcache_block_bytes >> 10), g_vcache_block != NULL ? memory_of(g_vcache_block) : "the textures' arena",
             g_vcache_block, block == NULL ? "; tablesmem2" : "", g_vcache_block == NULL ? "; vcachemem2 or none" : "",
             (unsigned)((g_tex_hi - g_tex_lo) >> 10), memory_of((const void *)g_tex_lo), (void *)g_tex_lo);
}

// Guest memory (the Wii's frames from the heap), the GPU's textures' arena (when `want_textures`)
// and the guest threads with the calling thread as the boot thread, holding the guest lock: what
// the title and the capture bench both need.
static WlResult guest_memory(const WlXbTitleConfig *cfg, const char *data_dir, bool want_textures, void **arena,
                             uint32_t *arena_bytes, WlXbThread **boot) {
    WlXbMemConfig mc;
    wl_xb_mem_config_default(&mc);
    mc.ram_bytes = (cfg->ram_mb != 0 ? cfg->ram_mb : 64u) << 20;
    mc.htab_bytes = cfg->htab_bytes != 0 ? cfg->htab_bytes : mc.htab_bytes;
    // the swap file the paging writes changed pages to when the frames run out (the title's hard
    // disk folder: on the card on the Wii)
    char swap_path[WL_FS_PATH_MAX + 16];
    snprintf(swap_path, sizeof swap_path, "%s/pagefile.sys", data_dir);
    mc.swap_path = cfg->swap_path != NULL ? cfg->swap_path : swap_path;
    mc.swap_bytes = cfg->swap_bytes;
    char flag[WL_FS_PATH_MAX];
    // guest frames lent by the heap ("oldreserve": none, keep_free_bytes all the heap's)
    snprintf(flag, sizeof flag, "%s/oldreserve", cfg->title_dir);
    uint32_t loan_bytes = wl_platform_fs_exists(flag) ? 0 : cfg->loan_bytes;
#if defined(__wii__)
    loan_bytes = loan_bytes < cfg->keep_free_bytes ? loan_bytes : cfg->keep_free_bytes;
#else
    {
        const char *mb = getenv("WL_XB_LOAN_MB");
        const char *kb = getenv("WL_XB_LOAN_KB");
        loan_bytes = 0; // (the host's own setting: the Wii's frame limit and cap are the run's)
        if (kb != NULL && kb[0] != '\0') {
            loan_bytes = (uint32_t)strtoul(kb, NULL, 10) << 10;
        } else if (mb != NULL && mb[0] != '\0') {
            loan_bytes = (uint32_t)strtoul(mb, NULL, 10) << 20;
        }
        if (wl_platform_fs_exists(flag)) {
            loan_bytes = 0;
        }
    }
#endif
    loan_bytes &= ~(WL_XB_PAGE * WL_XB_LOAN_STEP - 1u);
    if (loan_bytes != 0 && !wl_platform_heap_reclaims()) {
        WL_LOG_W(TAG, "guest frames: none lent by the heap (its allocator gives nothing back)");
        loan_bytes = 0;
    }
    if (loan_bytes == 0 && wl_platform_fs_exists(flag)) {
        WL_LOG_I(TAG, "guest frames: none lent by the heap (oldreserve)");
    }
    // a PTE looked for in its slot first ("ptescan": its whole group, as before)
    snprintf(flag, sizeof flag, "%s/ptescan", cfg->title_dir);
    mc.pte_scan = wl_platform_fs_exists(flag);
    if (mc.pte_scan) {
        WL_LOG_I(TAG, "page table: a PTE is looked for in its whole group (ptescan)");
    }
    // the write watch's look at a range: its pages' write epochs, the MMU only for the pages still
    // mapped ("oldwatch": every page through the MMU, as before)
    snprintf(flag, sizeof flag, "%s/oldwatch", cfg->title_dir);
    mc.old_watch = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    const char *ow = getenv("WL_XB_OLDWATCH");
    if (ow != NULL && ow[0] != '\0') {
        mc.old_watch = ow[0] != '0';
    }
#endif
    if (mc.old_watch) {
        WL_LOG_I(TAG, "write watch: every page of a range looked at through the MMU (oldwatch)");
    }
    // a page's packing for the page cache with interrupts on, after the MMU lock's section ("packirqoff":
    // inside it and the fault's exception context, as before)
    snprintf(flag, sizeof flag, "%s/packirqoff", cfg->title_dir);
    mc.pack_irq_off = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    const char *pk = getenv("WL_XB_PACKIRQOFF");
    if (pk != NULL && pk[0] != '\0') {
        mc.pack_irq_off = pk[0] != '0';
    }
#endif
    if (mc.pack_irq_off) {
        WL_LOG_I(TAG, "paging: pages packed with interrupts off, in the MMU lock and the fault (packirqoff)");
    }
    // the pager's integrity check (paging.c: each page hashed as it goes, compared as it comes back; "pagecheckoff": none)
    snprintf(flag, sizeof flag, "%s/pagecheckoff", cfg->title_dir);
    mc.page_check_off = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    const char *pco = getenv("WL_XB_PAGECHECKOFF");
    if (pco != NULL && pco[0] != '\0') {
        mc.page_check_off = pco[0] != '0';
    }
#endif
    // the dirty pages the clock passes unused written and kept clean (paging.c, "Laundering"; "launderold": left
    // until no clean page is found, as before)
    snprintf(flag, sizeof flag, "%s/launderold", cfg->title_dir);
    mc.launder_old = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    const char *lo = getenv("WL_XB_LAUNDEROLD");
    if (lo != NULL && lo[0] != '\0') {
        mc.launder_old = lo[0] != '0';
    }
#endif
    if (mc.launder_old) {
        WL_LOG_I(TAG, "paging: changed pages written only when no clean page is found (launderold)");
    }
    // frames leaving the paging (the heap's loan, the shot reserve): a try looked at first and refused before any
    // page goes, a pinned page moved ("frameretireold": evicting as it goes, a pinned page refusing it, as before)
    snprintf(flag, sizeof flag, "%s/frameretireold", cfg->title_dir);
    mc.retire_old = wl_platform_fs_exists(flag) || host_switch("WL_XB_FRAMERETIREOLD");
    if (mc.retire_old) {
        WL_LOG_I(TAG, "paging: frames leave the paging as before (frameretireold: a refused try takes frames)");
    }
    // the pages of converted textures give their frames back first ("notexfirst": the clock alone)
    snprintf(flag, sizeof flag, "%s/notexfirst", cfg->title_dir);
    mc.converted_ordinary = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    const char *tf = getenv("WL_XB_TEXFIRST");
    if (tf != NULL && tf[0] != '\0') {
        mc.converted_ordinary = tf[0] == '0';
    }
#endif
    if (mc.converted_ordinary) {
        WL_LOG_I(TAG, "converted textures' pages: no sooner than others (notexfirst)");
    }
    // of them any page not stored to since its conversion ("texfirstold": a file's clean copies alone, as before)
    snprintf(flag, sizeof flag, "%s/texfirstold", cfg->title_dir);
    mc.texfirst_old = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    const char *tfo = getenv("WL_XB_TEXFIRSTOLD");
    if (tfo != NULL && tfo[0] != '\0') {
        mc.texfirst_old = tfo[0] != '0';
    }
#endif
    if (mc.texfirst_old && !mc.converted_ordinary) {
        WL_LOG_I(TAG, "converted textures' pages: a file's clean copies alone go first (texfirstold)");
    }
    // the page cache's share of the frames: none by default (a console run's 853 frames, the guest's again, cut
    // evictions by an eighth and saved 1.15 s of packing for 0.5 s more card reads); "pagecacheold"
    // (WL_XB_PAGECACHEOLD): a twelfth of the pool as before; "pagecache" holding its KB (empty: none) beats both,
    // and the host's WL_XB_PAGE_CACHE_KB wins over all (paging.c)
    uint32_t pagecache_kb = 0;
    const char *pagecache_how = "none (the default)";
    if (title_flag(cfg, "pagecache", &pagecache_kb)) {
        mc.page_cache_bytes = pagecache_kb << 10;
        pagecache_how = "set by pagecache";
        WL_LOG_I(TAG, "pagecache: the page cache %u KB of the frames", (unsigned)pagecache_kb);
    } else if (title_flag(cfg, "pagecacheold", NULL) || host_switch("WL_XB_PAGECACHEOLD")) {
        mc.page_cache_bytes = WL_XB_PAGE_CACHE_AUTO;
        pagecache_how = "a twelfth of the pool (pagecacheold)";
        WL_LOG_I(TAG, "pagecacheold: the page cache a twelfth of the pool, as before");
    }
#if !defined(__wii__)
    const char *pagecache_env = getenv("WL_XB_PAGE_CACHE_KB");
    if (pagecache_env != NULL && pagecache_env[0] != '\0') {
        pagecache_how = "set by WL_XB_PAGE_CACHE_KB";
    }
#endif
#if !defined(__wii__)
    {
        // a frame limit: the host pages as the Wii does (for a title run at the Wii's size)
        mc.frame_limit_bytes = cfg->frame_pool_bytes & ~(WL_XB_PAGE - 1u);
        const char *mb = getenv("WL_XB_FRAME_MB");
        const char *kb = getenv("WL_XB_FRAME_KB");
        if (kb != NULL && kb[0] != '\0') {
            mc.frame_limit_bytes = (uint32_t)strtoul(kb, NULL, 10) << 10;
        } else if (mb != NULL && mb[0] != '\0') {
            mc.frame_limit_bytes = (uint32_t)strtoul(mb, NULL, 10) << 20;
        }
        mc.frame_limit_bytes &= ~(WL_XB_PAGE - 1u);
        if (mc.frame_limit_bytes != 0) {
            WL_LOG_I(TAG, "guest frames: %u KB (a frame limit: paged as on the Wii)", (unsigned)(mc.frame_limit_bytes >> 10));
        }
    }
#endif
    // the guest memory's protection as the XDK's Memory Management has it (mem.h): "protold" every
    // page read-write, as before; "protcrash" (opt-in, a bisection aid) a departure a crash report
    mc.prot_old = title_flag(cfg, "protold", NULL) || host_switch("WL_XB_PROTOLD");
    mc.prot_crash = title_flag(cfg, "protcrash", NULL) || host_switch("WL_XB_PROTCRASH");
    // The hottest tables in MEM1, had before the frames take its rest (RVL Programming Primer 6.1.3
    // p.89: MEM2 is slower; GC Architecture Guide 2 p.I-9: 1T-SRAM's random access at full speed):
    // the page table (each TLB miss's table search) with the guest memory's tables after it in one
    // block ("tablesmem2": the heap's, MEM2's, after the frames, as before), and the vertex arrays'
    // arena ("vcachemem2": the end of the textures' arena). What they take of MEM1's frames the
    // frames get back from MEM2's block (less given back to the heap below), so the frames, the
    // textures and the heap's room come out as before. The GP's memory counters see MEM1 only
    // (man GXReadMemMetric): the vertex arena's fetches count there now, the textures' never.
    uint8_t *tables_block = NULL;
    uint32_t tables_block_bytes = 0, htab_part = 0;
    if (!(title_flag(cfg, "tablesmem2", NULL) || host_switch("WL_XB_TABLESMEM2"))) {
        uint32_t est = wl_xb_mem_tables_estimate(&mc, mc.ram_bytes >> WL_XB_PAGE_SHIFT);
#if defined(__wii__)
        htab_part = mc.htab_bytes;
        tables_block = memalign(mc.htab_bytes, htab_part + est);
#else
        tables_block = aligned_alloc(32, est);
#endif
        if (tables_block != NULL) {
            tables_block_bytes = htab_part + est;
            mc.htab_block = htab_part != 0 ? tables_block : NULL;
            mc.tables_arena = tables_block + htab_part;
            mc.tables_bytes = est;
        }
    }
    uint32_t vbytes = 0;
    bool vertices_from_textures = false;
    if (want_textures && !(title_flag(cfg, "vcachemem2", NULL) || host_switch("WL_XB_VCACHEMEM2"))) {
        vbytes = vcache_kb_of(cfg) << 10;
#if defined(__wii__)
        g_vcache_block = vbytes != 0 ? memalign(32, vbytes) : NULL;
#else
        g_vcache_block = vbytes != 0 ? aligned_alloc(32, vbytes) : NULL;
#endif
        vbytes = g_vcache_block != NULL ? vbytes : 0u;
        g_vcache_block_bytes = vbytes;
        // (the adapter took them from the textures' arena when it left 8 MB: so does this)
        vertices_from_textures = vbytes != 0 && cfg->texture_bytes >= vbytes + (8u << 20);
    }
    {
        // the GPU's flight recorder (xbox/gpu/nv2a_flight.h): its ring had here too, out of what the guest's frames
        // take ("noflight": none); the checkers' faults held for automatic sets (xbox/runtime/shotkey.h: "noautoset";
        // the host's on asking, WL_XB_AUTOSET=1)
        bool autoset = !title_flag(cfg, "noautoset", NULL) && !host_switch("WL_XB_NOAUTOSET");
#if !defined(__wii__)
        autoset = autoset && host_switch("WL_XB_AUTOSET");
#endif
        wl_nv2a_flight_start(title_flag(cfg, "noflight", NULL) || host_switch("WL_XB_NOFLIGHT") ? 0u
                                                                                                 : WL_NV2A_FLIGHT_DRAWS,
                             autoset);
        wl_xb_shotkey_auto(autoset);
        // every press counts (shotkey.h: a press while a set is written takes one without a capture, and a badge)
        wl_xb_shotkey_every_press(!title_flag(cfg, "pressold", NULL) && !host_switch("WL_XB_PRESSOLD"));
        // the button held for the loader without a harness: the exit asked for from the interrupt work
        // (shotkey.h; "homeexitold": left from there itself, as before)
        wl_xb_shotkey_home_exit_old(title_flag(cfg, "homeexitold", NULL) || host_switch("WL_XB_HOMEEXITOLD"));
        // an automatic set while a stream runs: its flight record alone (shotkey.h; "streamsetold": the whole set)
        wl_xb_shotkey_stream_sets(title_flag(cfg, "streamsetold", NULL) || host_switch("WL_XB_STREAMSETOLD"));
        // every draw's positions and screen box (xbox/gpu/nv2a_drawwatch.h; "nodrawwatch": none), its 102 KB had here;
        // a batch's positions sampled ("drawwatchfull": every one, as before)
        wl_nv2a_drawwatch_every = title_flag(cfg, "drawwatchfull", NULL) || host_switch("WL_XB_DRAWWATCHFULL");
        wl_nv2a_drawwatch_start(!title_flag(cfg, "nodrawwatch", NULL) && !host_switch("WL_XB_NODRAWWATCH"));
    }
    // the TV's picture in every set (play.h; "notvshot": none), its XFB's room in the reserve below
    wl_xb_play_tv_shot(!title_flag(cfg, "notvshot", NULL) && !host_switch("WL_XB_NOTVSHOT"));
#if defined(__wii__)
    // the console's picture's bands had once (play.h), here: out of what the frames take, not the heap's room
    // ("shotold": each shot's from the heap, as before 2026-10-27)
    // (the lean build: no sets, no reserve; lean.h)
    // (lent to the guest's frames while idle, play.h: "shotlendold" holds it idle, as before 2026-10-30)
    wl_xb_play_shot_lend_set(!title_flag(cfg, "shotlendold", NULL));
    wl_xb_play_shot_reserve(!WL_XB_LEAN && !title_flag(cfg, "shotold", NULL));
    // the card's buffers for files grown ahead (fs.h) too ("growlate": each at its first file, mid-run)
    if (!title_flag(cfg, "growlate", NULL)) {
        (void)wl_platform_fs_grow_reserve();
    }
    {
        uint32_t want = cfg->frame_pool_bytes & ~(WL_XB_PAGE - 1u);
        void *pool[2] = {NULL, NULL};
        uint32_t bytes[2] = {0, 0};
        if (want != 0) {
            pool[0] = memalign(WL_XB_PAGE, want);
            bytes[0] = pool[0] != NULL ? want : 0;
        } else {
            // the two largest blocks the heap gives, held while probing: MEM1's rest first, while
            // sbrk is still there (libogc's sbrk moves on to MEM2 for good at the first request
            // MEM1 cannot hold, and MEM1's rest is then out of malloc's reach: a probe that began
            // with MEM2's block left ~7 MB of MEM1 to nobody), then MEM2's
            WlPlatformHeapInfo h;
            wl_platform_heap_info(&h);
            bool mem1_first = h.known && h.elsewhere != 0;
            pool[0] = largest_block(h.known ? h.top : 0, &bytes[0]);
            wl_platform_heap_info(&h);
            if (mem1_first && h.elsewhere == 0) {
                WL_LOG_W(TAG, "guest frames: MEM1's rest was not had (sbrk moved on to MEM2)");
            }
            pool[1] = largest_block(mem1_first ? (h.elsewhere != 0 ? h.elsewhere : h.top) : 0, &bytes[1]);
            // then `keep_free_bytes` and the textures' arena given back from the larger block first
            // (MEM2's): the host side keeps one piece at MEM2's top, the frames MEM1's faster memory
            uint32_t give = cfg->keep_free_bytes + cfg->texture_bytes;
            // (less what MEM1 holds now of what this gave back for before: the tables, the vertices)
            uint32_t moved = tables_block_bytes + (vertices_from_textures ? vbytes : 0u);
            give = give > moved ? give - moved : 0u;
            unsigned larger = bytes[0] >= bytes[1] ? 0u : 1u;
            for (unsigned k = 0; k < 2u && give != 0; k++) {
                unsigned i = k == 0 ? larger : 1u - larger;
                if (pool[i] == NULL) {
                    continue;
                }
                free(pool[i]);
                uint32_t keep = bytes[i] > give + (1u << 20) ? bytes[i] - give : 0;
                give -= bytes[i] - keep < give ? bytes[i] - keep : give;
                pool[i] = keep != 0 ? memalign(WL_XB_PAGE, keep) : NULL;
                bytes[i] = pool[i] != NULL ? keep : 0;
            }
        }
        if (pool[0] == NULL && pool[1] == NULL) {
            WL_LOG_E(TAG, "no memory for guest frames");
            return WL_ERR_NOMEM;
        }
        for (unsigned i = 0, n = 0; i < 2u; i++) {
            if (pool[i] != NULL) {
                mc.frame_pools[n].base = pool[i];
                mc.frame_pools[n].bytes = bytes[i];
                WL_LOG_I(TAG, "guest frames: %u KB at %p", (unsigned)(bytes[i] >> 10), pool[i]);
                n++;
            }
        }
    }
#endif
    // the GPU's converted textures: an arena of their own, had now, while the heap's free memory is
    // still in one piece (the Wii: what the frame pools gave back for it)
    uint32_t texture_bytes = cfg->texture_bytes;
#if !defined(__wii__)
    {
        const char *mb = getenv("WL_XB_TEXTURE_MB"); // the Wii's arena on the host
        if (mb != NULL && mb[0] != '\0') {
            texture_bytes = (uint32_t)strtoul(mb, NULL, 10) << 20;
        }
    }
#endif
    if (vertices_from_textures && texture_bytes >= vbytes + (8u << 20)) {
        texture_bytes -= vbytes; // (the vertex arrays' part: in their own arena now)
    }
    texture_bytes &= ~31u;
    void *texture_arena = NULL;
    if (want_textures && texture_bytes != 0) {
#if defined(__wii__)
        texture_arena = memalign(32, texture_bytes);
#else
        texture_arena = aligned_alloc(32, texture_bytes);
#endif
        if (texture_arena == NULL) {
            WL_LOG_W(TAG, "no %u KB for the textures' arena: they share the heap", (unsigned)(texture_bytes >> 10));
        }
    }
    *arena = texture_arena;
    *arena_bytes = texture_bytes;
    g_tex_lo = (uintptr_t)texture_arena;
    g_tex_hi = texture_arena != NULL ? g_tex_lo + texture_bytes : 0u;
    uint32_t loan_first = 0;
    uint32_t shot_first = 0, shot_frames = 0;
#if defined(__wii__)
    if (loan_bytes != 0) {
        // the heap's lent frames: had last, above the textures' arena (a tail given back joins the
        // heap's free top, or the free block above it), a pool after MEM1's (before the last pool)
        // so that they are paging frames, not the page cache's (the last ones)
        void *loan = memalign(WL_XB_PAGE, loan_bytes);
        if (loan == NULL) {
            WL_LOG_W(TAG, "guest frames: no %u KB for the heap's loan", (unsigned)(loan_bytes >> 10));
            loan_bytes = 0;
        } else {
            unsigned at = mc.frame_pools[1].bytes != 0 ? 1u : 0u; // (one pool: before it)
            memmove(&mc.frame_pools[at + 1u], &mc.frame_pools[at],
                    (WL_XB_MAX_FRAME_POOLS - 1u - at) * sizeof mc.frame_pools[0]);
            mc.frame_pools[at].base = loan;
            mc.frame_pools[at].bytes = loan_bytes;
            loan_first = 1u + (at != 0 ? mc.frame_pools[0].bytes / WL_XB_PAGE : 0u);
            g_loan_block = loan;
            g_loan_lo = (uintptr_t)loan;
            g_loan_hi = g_loan_lo + loan_bytes;
            WL_LOG_I(TAG, "guest frames: %u KB at %p lent by the heap (given back as it needs them)",
                     (unsigned)(loan_bytes >> 10), loan);
        }
    }
    {
        // the shot reserve's block, a pool before the last (paging frames, not the page cache's: the last pool's
        // end), lent to the guest while no picture needs it (play.h, frame_lend.h; "shotlendold": held idle)
        void *shot = NULL;
        uint32_t shot_bytes = 0;
        unsigned pools = 0;
        while (pools < WL_XB_MAX_FRAME_POOLS && mc.frame_pools[pools].bytes != 0) {
            pools++;
        }
        if (pools != 0 && pools < WL_XB_MAX_FRAME_POOLS && wl_xb_play_shot_pool(&shot, &shot_bytes)) {
            unsigned at = pools - 1u;
            mc.frame_pools[pools] = mc.frame_pools[at];
            mc.frame_pools[at].base = shot;
            mc.frame_pools[at].bytes = shot_bytes;
            shot_first = 1u;
            for (unsigned i = 0; i < at; i++) {
                shot_first += mc.frame_pools[i].bytes / WL_XB_PAGE;
            }
            shot_frames = shot_bytes / WL_XB_PAGE;
            WL_LOG_I(TAG, "guest frames: %u KB at %p, the shot reserve's (lent while no picture needs it)",
                     (unsigned)(shot_bytes >> 10), shot);
        }
    }
#else
    if (loan_bytes != 0 && mc.frame_limit_bytes > loan_bytes) {
        // the loan's first frame: the paging's last ones by default; WL_XB_LOAN_FIRST=<frame> places it as the Wii
        // does (1281: after MEM1's 5120 KB, among the first frames the boot's pages get)
        const char *lf = getenv("WL_XB_LOAN_FIRST");
        loan_first = lf != NULL && lf[0] != '\0' ? (uint32_t)strtoul(lf, NULL, 10) : 0u;
        WL_LOG_I(TAG, "guest frames: %u KB of them lent by the heap (given back as it needs them), from frame %u",
                 (unsigned)(loan_bytes >> 10), (unsigned)loan_first);
    } else {
        loan_bytes = 0;
    }
#endif
#if !defined(__wii__)
    {
        // the Wii's heap on the host: what is allocated from here on (the guest memory's tables, the
        // threads' stacks, the GPU's and everyone's buffers: on the Wii all of it comes out of
        // keep_free_bytes, the frames and the textures' arena being had already) capped, so that a
        // run shows what would fail first. The host's own stand-ins (the software GX of the
        // screenshots, the GX recorders) are not counted (mem_census.h). WL_XB_HEAP_MB=12 is the Wii's.
        const char *mb = getenv("WL_XB_HEAP_MB");
        const char *kb = getenv("WL_XB_HEAP_KB");
        size_t cap = 0;
        if (kb != NULL && kb[0] != '\0') {
            cap = (size_t)strtoul(kb, NULL, 10) << 10;
        } else if (mb != NULL && mb[0] != '\0') {
            cap = (size_t)strtoul(mb, NULL, 10) << 20;
        }
        if (cap != 0) {
            WlResult capped = wl_platform_heap_cap(cap);
            WL_LOG_I(TAG, "host heap: %u KB from here on, as the Wii's (%s)", (unsigned)(cap >> 10),
                     capped == WL_OK ? "capped" : wl_result_name(capped));
        }
        // who holds it, by call site, now and at its peak (WL_XB_HEAP_SITES=<KB>: blocks of at
        // least that by their callers, the smaller ones by size), in the exit's census
        const char *sites = getenv("WL_XB_HEAP_SITES");
        if (sites != NULL && sites[0] != '\0') {
            static uint64_t storage[(1024u * sizeof(WlHeapSite) + 65536u * sizeof(WlHeapSiteBlock)) / 8u + 1u];
            WlResult tracked =
                wl_platform_heap_track_sites(storage, sizeof storage, 1024u, (size_t)strtoul(sites, NULL, 10) << 10);
            WL_LOG_I(TAG, "host heap: by call site from here on (%s)", wl_result_name(tracked));
        }
    }
#else
    // who holds the host side's heap, by call site, from here on (after the frames and the arena): the blocks of
    // 2 KB or more by their two callers (addresses for addr2line on the ELF), the smaller by size, in the
    // minute's census ("census sites:") and the exit's (since 2026-10-30: a census had left 3.8 MB as
    // "other"); "heapsitesoff": not tracked, as before
    if (!title_flag(cfg, "heapsitesoff", NULL)) {
        static uint64_t sites_storage[(256u * sizeof(WlHeapSite) + 2048u * sizeof(WlHeapSiteBlock)) / 8u + 1u];
        WlResult tracked = wl_platform_heap_track_sites(sites_storage, sizeof sites_storage, 256u, 2u << 10);
        WL_LOG_I(TAG, "heap sites: blocks of 2 KB or more by call site from here on, %u KB of tables (%s)",
                 (unsigned)(sizeof sites_storage >> 10), wl_result_name(tracked));
    } else {
        WL_LOG_I(TAG, "heapsitesoff: the heap not tracked by call site");
    }
#endif
    // the heap's high-water marks from here on (mem_census.h): the host side's own use, which
    // keep_free_bytes holds on the Wii, exact (the census and the exit print them)
    wl_platform_heap_mark();
    // the Wii's DSI handler's rules (dsi_plan.h): "dsiold" the old ones, "olddsifp" the slow path's
    // f0-f13 as doubles only (WL_XB_DSIOLD, WL_XB_OLDDSIFP: accepted on the host, which has no DSI)
    snprintf(flag, sizeof flag, "%s/dsiold", cfg->title_dir);
    uint32_t dsi_rules = wl_platform_fs_exists(flag) || getenv("WL_XB_DSIOLD") != NULL ? WL_XB_DSI_OLD : 0u;
    snprintf(flag, sizeof flag, "%s/olddsifp", cfg->title_dir);
    dsi_rules |= wl_platform_fs_exists(flag) || getenv("WL_XB_OLDDSIFP") != NULL ? WL_XB_DSI_OLD_FP : 0u;
    wl_xb_dsi_set_rules(dsi_rules);
    wl_xb_fpest_boot(cfg->title_dir); // (fpest.h: the Wii's estimates against the models, RSQ's ulps; "nofpestcheck")
    // "targetcleanold" (WL_XB_TARGETCLEANOLD): a depth save counts the park's block clean as far as the back buffer's
    // size, as before (gx_target.h, wl_gx_target_set_clean_old); and targetverify's findings named
    snprintf(flag, sizeof flag, "%s/targetcleanold", cfg->title_dir);
    wl_gx_target_set_clean_old(wl_platform_fs_exists(flag) || getenv("WL_XB_TARGETCLEANOLD") != NULL);
    wl_gx_target_set_describer(describe_memory, NULL);
    WlResult r = wl_xb_mem_init(&mc);
    if (r == WL_OK) {
        placement_status(&mc, tables_block, tables_block_bytes, htab_part);
        WlXbMemStats ms;
        wl_xb_mem_stats(&ms);
        if (ms.frames_total != 0) {
            // (the card's count of the frames the guest pages in: one app's 10241, the cache's 9388)
            WL_LOG_I(TAG, "guest frames: %u in all (%u KB) for the pages, the page cache %s", (unsigned)ms.frames_total,
                     (unsigned)(ms.frames_total * (WL_XB_PAGE >> 10)), pagecache_how);
        }
    }
    if (r == WL_OK && shot_frames != 0) {
        wl_xb_play_shot_pool_start(shot_first, shot_frames); // (out of the paging at once: lent once idle)
    }
    if (r == WL_OK && loan_bytes != 0) {
        g_loan_left = loan_bytes / WL_XB_PAGE;
        // "floorold" (WL_XB_FLOOROLD): the first floor (nothing given ahead, no margin, the kept blocks not counted)
        bool floor_old = title_flag(cfg, "floorold", NULL) || host_switch("WL_XB_FLOOROLD");
        wl_xb_loan_floor_old(floor_old);
        if (floor_old) {
            WL_LOG_I(TAG, "floorold: the heap's floor as before");
        }
        // (both set before the start, which gives the boot's part ahead unless one says not to)
        bool lazy = title_flag(cfg, "loanlazy", NULL) || host_switch("WL_XB_LOANLAZY");
        if (lazy) {
            wl_xb_loan_floor(false); // (the heap's floor off: given back only when an allocation fails)
        }
        WlResult lr = wl_xb_loan_start(loan_first, g_loan_left, loan_give, NULL);
        if (lr == WL_OK && lazy) {
            WL_LOG_I(TAG, "loanlazy: the heap's lent frames given back only when an allocation fails");
        }
        if (lr != WL_OK) {
            // (the frames stay the guest's: a reserve that much smaller)
            WL_LOG_W(TAG, "guest frames: the heap's loan not started (%s): kept as frames", wl_result_name(lr));
        }
    }
    if (r == WL_OK) {
        r = wl_xb_fault_install();
    }
    if (r == WL_OK) {
        WlXbThreadConfig tc;
        wl_xb_thread_config_default(&tc);
        // a file "deterministic" in the title's folder (WL_XB_DETERMINISTIC on the host): the virtual
        // clock on the console too, for a run to compare with the host's
        char det_flag[WL_FS_PATH_MAX];
        snprintf(det_flag, sizeof det_flag, "%s/deterministic", cfg->title_dir);
        tc.deterministic = cfg->deterministic || wl_platform_fs_exists(det_flag);
        // a file "nopreempt" (WL_XB_NOPREEMPT on the host): the turns as before (thread.h's preempt)
        snprintf(det_flag, sizeof det_flag, "%s/nopreempt", cfg->title_dir);
        tc.preempt = !wl_platform_fs_exists(det_flag);
#if !defined(__wii__)
        tc.preempt = tc.preempt && getenv("WL_XB_NOPREEMPT") == NULL;
#endif
        if (!tc.preempt) {
            WL_LOG_I(TAG, "nopreempt: no hand-off to a thread back from the card or after a quantum's wait");
        }
        // a file "fullsafe" (WL_XB_FULL_SAFE on the host): every safe point with a thread ready leaves
        // the attention up, as before the quiet windows (thread.h, wl_xb_thread_set_quiet_points)
        snprintf(det_flag, sizeof det_flag, "%s/fullsafe", cfg->title_dir);
        bool full_safe = wl_platform_fs_exists(det_flag);
#if !defined(__wii__)
        full_safe = full_safe || getenv("WL_XB_FULL_SAFE") != NULL;
#endif
        wl_xb_thread_set_quiet_points(!full_safe);
        if (full_safe) {
            WL_LOG_I(TAG, "fullsafe: every safe point with a thread ready looks again at the next backward jump");
        }
        // a file "bigstacks": the host stacks of before 2026-10-18 (256 KB at most, not 128)
        snprintf(det_flag, sizeof det_flag, "%s/bigstacks", cfg->title_dir);
        g_big_stacks = wl_platform_fs_exists(det_flag);
        if (g_big_stacks) {
            tc.host_stack_bytes = 256u << 10;
            WL_LOG_I(TAG, "host stacks: 256 KB at most (bigstacks)");
        }
        // a file "reapgrace" (WL_XB_REAPGRACE on the host): an ended thread's host stack goes back by a
        // 2 s timer and its condition never, as before 2026-10-27 (thread.h's reap_grace)
        snprintf(det_flag, sizeof det_flag, "%s/reapgrace", cfg->title_dir);
        tc.reap_grace = wl_platform_fs_exists(det_flag);
        // a file "oldx87" (WL_XB_OLDX87): a new thread's x87 control word 0x037F, as before 2026-10-27,
        // not the Xbox kernel's 0x027F (thread.h's x87_old)
        snprintf(det_flag, sizeof det_flag, "%s/oldx87", cfg->title_dir);
        tc.x87_old = wl_platform_fs_exists(det_flag);
        // a file "x87watch" (WL_XB_X87WATCH): every x87 control word the title loads counted (fpstate.h)
        snprintf(det_flag, sizeof det_flag, "%s/x87watch", cfg->title_dir);
        bool x87watch = wl_platform_fs_exists(det_flag);
#if !defined(__wii__)
        tc.reap_grace = tc.reap_grace || getenv("WL_XB_REAPGRACE") != NULL;
        tc.x87_old = tc.x87_old || getenv("WL_XB_OLDX87") != NULL;
        x87watch = x87watch || getenv("WL_XB_X87WATCH") != NULL;
#endif
        wl_xb_fpstate_set_x87watch(x87watch);
        if (x87watch) {
            WL_LOG_I(TAG, "x87watch: the x87 control words the title loads counted");
        }
        if (tc.reap_grace || tc.x87_old) {
            WL_LOG_I(TAG, "%s%s", tc.reap_grace ? "reapgrace: ended threads' host stacks by a 2 s timer, conditions kept; " : "",
                     tc.x87_old ? "oldx87: new threads' x87 control word 0x037F" : "");
        }
#if !defined(__wii__)
        // the deterministic mode's costs: WL_XB_DET_NS=<backward jump>,<kernel call>,<device access>
        const char *det_ns = getenv("WL_XB_DET_NS");
        if (det_ns != NULL && det_ns[0] != '\0') {
            unsigned be = 0, call = 0, dev = 0;
            if (sscanf(det_ns, "%u,%u,%u", &be, &call, &dev) >= 1) {
                tc.det_backedge_ns = be;
                tc.det_call_ns = call != 0 ? call : tc.det_call_ns;
                tc.det_device_ns = dev != 0 ? dev : tc.det_device_ns;
            }
        }
#endif
        r = wl_xb_threads_init(&tc, boot);
    }
    if (r == WL_OK) {
        r = wl_xb_thread_setup_guest(*boot, 0x10000u, 0, 0, 0);
    }
    if (r != WL_OK) {
        WL_LOG_E(TAG, "guest memory: %s", wl_result_name(r));
    }
    return r;
}

// The play harness's setting (play.h): the title's, or on the Wii the first line of play.cfg in the
// title's folder when there is one.
static const char *play_setting(const WlXbTitleConfig *cfg) {
    const char *play = cfg->play;
#if defined(__wii__)
    static char line[160];
    if (play == NULL) {
        char path[WL_FS_PATH_MAX];
        WlPlatformFile *pf = NULL;
        snprintf(path, sizeof path, "%s/play.cfg", cfg->title_dir);
        if (wl_platform_fs_open(path, WL_FILE_READ, &pf) == WL_OK) {
            uint32_t got = 0;
            wl_platform_fs_read_some_at(pf, 0, line, sizeof line - 1u, &got);
            wl_platform_fs_close(pf);
            line[got] = '\0';
            line[strcspn(line, "\r\n")] = '\0';
            play = line;
        }
    }
#endif
    return play;
}

// The switches that leave work out of what GX gets (gx_direct.h, WlGxBisect), to find what hangs a
// console's GPU by halving: files of the title's folder (or switch=), each off when absent. "gxnotex":
// every texture one fixed texture; "gxnotlut": the colour-indexed ones only; "gxtlutmem1": the TLUTs
// loaded from copies in MEM1; "gxmaxdraws" (its text N): only a frame's first N primitives;
// "gxnoquad": no quad of the targets; "gxnozrestore": the back buffer's restore without its depth;
// "gxnocopy": no texture copy out of the EFB; "gxtexgap": the vertex's texture coordinates in the
// descriptor's slots of their own names, gaps and all (the layout that hung); "gxlatez": no early depth
// test; "gxvtxinv": GX's vertex cache invalidated before every primitive.
static bool title_flag(const WlXbTitleConfig *cfg, const char *name, uint32_t *value) {
    char flag[WL_FS_PATH_MAX];
    WlPlatformFile *f = NULL;
    char text[16];
    uint32_t got = 0;

    snprintf(flag, sizeof flag, "%s/%s", cfg->title_dir, name);
    if (!wl_platform_fs_exists(flag)) {
        return false;
    }
    if (value != NULL && wl_platform_fs_open(flag, WL_FILE_READ, &f) == WL_OK) {
        wl_platform_fs_read_some_at(f, 0, text, sizeof text - 1u, &got);
        wl_platform_fs_close(f);
        text[got] = '\0';
        *value = (uint32_t)strtoul(text, NULL, 10);
    }
    return true;
}

// The flight video (flightvideo.h): the last frames whole, its ring's XFBs had by the video with its own. Asked for
// since 2026-10-30 ("flightvideo": WL_XB_FLIGHTVIDEO_FRAMES, holding a number: that many): its ring's 2400 KB came out of
// the guest's frames (MEM1's 5760 KB of them 3072, 8805 frames 8189), and the testing run read file pages back 230
// times as often (737,764; I/O 1676 s of its 3306): 2.6 frames a second, the run before's 6.6. "noflightvideo": none; the
// lean build none; the host's WL_XB_FLIGHTVIDEO=N.
static void flightvideo_option(const WlXbTitleConfig *cfg) {
    uint32_t frames = 0;
    bool asked = title_flag(cfg, "flightvideo", &frames);
    bool off = WL_XB_LEAN || title_flag(cfg, "noflightvideo", NULL) || host_switch("WL_XB_NOFLIGHTVIDEO");
#if defined(__wii__)
    bool unasked = !off && !asked;
    off = off || !asked;
#else
    bool unasked = false;
    (void)asked; // (the host: WL_XB_FLIGHTVIDEO=N, flightvideo.c)
#endif
    uint32_t n = wl_xb_flightvideo_config(cfg->title_dir, off, frames);
    if (unasked) {
        WL_LOG_I(TAG, "flightvideo: off (a file \"flightvideo\" asks for its ring: 600 KB a frame out of the guest's "
                      "frames)");
    } else if (off) {
        WL_LOG_I(TAG, "flightvideo: off (noflightvideo)");
    } else if (n != 0u) {
        WL_LOG_I(TAG, "flightvideo: a ring of %u frames whole asked of the video (flightvideo.h)", (unsigned)n);
    }
}

// "textrace" (WL_XB_TEXTRACE on the host, its value the options): the texture event trace
// (wl/platform/tex_trace.h), dumped to textrace-<N>.txt in the title folder (the play output folder when one is
// set: WL_XB_PLAY_OUT) at each play step shot and every 10 s; the file's number the options (1 images not hashed
// when made, 2 hashed again at their first bind of a frame). Off by default; on, it only reads (the frames drawn
// are the same) and takes ~330 KB.
static void tex_trace_option(const WlXbTitleConfig *cfg) {
    uint32_t options = 0;
    const char *dir = cfg->play_out != NULL ? cfg->play_out : cfg->title_dir;
    bool on = title_flag(cfg, "textrace", &options);
#if !defined(__wii__)
    const char *env = getenv("WL_XB_TEXTRACE");

    if (env != NULL) {
        on = true;
        options = (uint32_t)strtoul(env, NULL, 10);
    }
#endif
    if (on) {
        (void)wl_tex_trace_start(dir, options);
    }
}

// "spdprefetchold": speculative bus access off and the dcbt ahead of the vertex data back, as before
static bool spd_prefetch_old_of(const WlXbTitleConfig *cfg) {
    return title_flag(cfg, "spdprefetchold", NULL) || getenv("WL_XB_SPDPREFETCHOLD") != NULL;
}

static void gx_bisect_options(const WlXbTitleConfig *cfg) {
    WlGxBisect b;

    memset(&b, 0, sizeof b);
    b.no_textures = title_flag(cfg, "gxnotex", NULL);
    b.no_tlut = title_flag(cfg, "gxnotlut", NULL);
    b.tlut_mem1 = title_flag(cfg, "gxtlutmem1", NULL);
    title_flag(cfg, "gxmaxdraws", &b.max_draws);
    b.no_quads = title_flag(cfg, "gxnoquad", NULL);
    b.no_z_restore = title_flag(cfg, "gxnozrestore", NULL);
    b.no_copies = title_flag(cfg, "gxnocopy", NULL);
    b.texcoord_gaps = title_flag(cfg, "gxtexgap", NULL);
    b.late_z = title_flag(cfg, "gxlatez", NULL);
    b.vtx_inval = title_flag(cfg, "gxvtxinv", NULL);
    // ("gxxfsafe" or WL_XB_GX_XF_SAFE: the transform unit's flush strip before every primitive that follows raster
    // state, as the SDK's GX_XF_FLUSH_SAFE, not only after a token, a copy or a draw-done: gx_direct.h)
    wl_gx_direct_set_xf_flush_safe(title_flag(cfg, "gxxfsafe", NULL) || getenv("WL_XB_GX_XF_SAFE") != NULL);
    // ("gxcimiplin" or WL_XB_GX_CI_MIP_LINEAR: a mipmapped colour-indexed texture's levels blended when its filter
    // asks, as before; the SDK refuses it, and a10's GPU hung on one: platform.h's wl_gx_min_filter_legal)
    wl_gx_set_ci_mip_linear(title_flag(cfg, "gxcimiplin", NULL) || getenv("WL_XB_GX_CI_MIP_LINEAR") != NULL);
    // (the old ways, for an A/B: "gxpipe32" a vertex's words a word a store, "gxcopyfilter" the copy filter
    // written around each texture copy, "gxrestorewhole" (or WL_XB_RESTORE_WHOLE) the whole park put back)
    b.pipe32 = title_flag(cfg, "gxpipe32", NULL);
    b.copy_filter = title_flag(cfg, "gxcopyfilter", NULL);
    b.restore_whole = title_flag(cfg, "gxrestorewhole", NULL) || getenv("WL_XB_RESTORE_WHOLE") != NULL;
    // ("gxtlutall" a TLUT loaded at each colour-indexed bind, "gxregions" libogc's 32K texture cache regions)
    b.tlut_always = title_flag(cfg, "gxtlutall", NULL) || getenv("WL_XB_TLUT_ALL") != NULL;
    b.regions_libogc = title_flag(cfg, "gxregions", NULL) || getenv("WL_XB_GX_REGIONS") != NULL;
    // ("gxtmemshare" the texture cache regions as before, maps 3-7 on each other's halves)
    b.tmem_shared = title_flag(cfg, "gxtmemshare", NULL) || getenv("WL_XB_GX_TMEM_SHARE") != NULL;
    // ("gxtmemb" layout B: each map's halves in opposite banks and of one size, as libogc's; gxtmemshare first)
    b.tmem_b = title_flag(cfg, "gxtmemb", NULL) || getenv("WL_XB_GX_TMEM_B") != NULL;
    // ("gxtmemapart" fix/gx-hang's layout: maps 0-2 128K even halves under 32K odd ones, maps 5-7 in the odd bank;
    // else layout C, only the kinds of region libogc gives a texture, with room for the mip levels)
    b.tmem_apart = title_flag(cfg, "gxtmemapart", NULL) || getenv("WL_XB_GX_TMEM_APART") != NULL;
    // ("gxtexload" each texture bind that changes anything GX_LoadTexObj's whole load, "gxarrayall" GX_SetArray
    // at each call)
    b.tex_whole = title_flag(cfg, "gxtexload", NULL) || getenv("WL_XB_TEX_WHOLE") != NULL;
    b.arrays_always = title_flag(cfg, "gxarrayall", NULL) || getenv("WL_XB_ARRAYS_ALL") != NULL;
    b.pillarbox = title_flag(cfg, "pillarbox", NULL) || getenv("WL_XB_PILLARBOX") != NULL; // (16:9: the old copy, not drawn narrow)
    b.narrow_mid = title_flag(cfg, "narrowmid", NULL) || getenv("WL_XB_NARROW_MID") != NULL; // (16:9: drawn in the middle columns)
    b.fence_eager = title_flag(cfg, "gxfenceeager", NULL) || getenv("WL_XB_GX_FENCE_EAGER") != NULL; // (a fence's token at once)
    b.maps_fixed = title_flag(cfg, "gxmapsfixed", NULL) || getenv("WL_XB_GX_MAPS_FIXED") != NULL; // (no texture maps as a cache)
    // ("gxhangtry": the GPU hang report's GP registers and recovery steps, which froze the console)
    b.hang_try = title_flag(cfg, "gxhangtry", NULL);
    // ("gxinitold": GX's state after init libogc's alone; "gxframeinvold": no cache invalidates at a frame's start)
    // ("l2old": the L2 cache left in the slow fetch mode Nintendo's OS and libogc set; else the fast one:
    // hwcount.h, wl_platform_cpu_tune: our sequence; "l2libogc" libogc's L2Enhance, "l2bco" HID4's reserved bit 5
    // too; "dcfaold" HID0's flush assist left on; speculative bus access on by default (with no dcbt
    // ahead: d40 -3.0% wall time twice, the lean d40 8.47 -> 8.77 fps), "spdprefetchold" both as before; never with
    // "batwide": a speculative load through a garbage pointer must not reach an address nothing answers, 9.1.5)
    bool spd_prefetch_old = spd_prefetch_old_of(cfg);
    {
        WlCpuTune tune = {
            .l2_fast = !(title_flag(cfg, "l2old", NULL) || getenv("WL_XB_L2OLD") != NULL),
            .l2_bco = title_flag(cfg, "l2bco", NULL) || getenv("WL_XB_L2BCO") != NULL,
            .l2_libogc = title_flag(cfg, "l2libogc", NULL) || getenv("WL_XB_L2LIBOGC") != NULL,
            .dcfa_keep = title_flag(cfg, "dcfaold", NULL) || getenv("WL_XB_DCFAOLD") != NULL,
            .spd0 = !title_flag(cfg, "batwide", NULL) &&
                    (!spd_prefetch_old || title_flag(cfg, "spd0", NULL) || getenv("WL_XB_SPD0") != NULL),
        };
        WlCpuTuneReport tuned;
        char tune_text[480];
        bool fast = wl_platform_cpu_tune(&tune, &tuned);
        WL_LOG_I(TAG, "L2 cache: %s", !tune.l2_fast ? "the slow fetch mode kept (l2old)"
                                      : fast       ? "the fast fetch mode on"
                                                   : "the fast fetch mode not taken");
        wl_cpu_tune_text(&tune, &tuned, tune_text, sizeof tune_text);
        WL_LOG_I(TAG, "%s", tune_text);
    }
    b.init_libogc = title_flag(cfg, "gxinitold", NULL) || getenv("WL_XB_GX_INIT_OLD") != NULL;
    b.frame_inv_old = title_flag(cfg, "gxframeinvold", NULL) || getenv("WL_XB_GX_FRAME_INV_OLD") != NULL;
    // (the frame buffer as before the SDK audit: "quadditherold", "copyclearold", "efbfmtold", "copyiaold")
    b.quad_dither_old = title_flag(cfg, "quadditherold", NULL) || getenv("WL_XB_QUADDITHEROLD") != NULL;
    b.copy_clear_old = title_flag(cfg, "copyclearold", NULL) || getenv("WL_XB_COPYCLEAROLD") != NULL;
    b.efb_format_old = title_flag(cfg, "efbfmtold", NULL) || getenv("WL_XB_EFBFMTOLD") != NULL;
    b.copy_ia_old = title_flag(cfg, "copyiaold", NULL) || getenv("WL_XB_COPYIAOLD") != NULL;
    // (the texture state flush around a draw's map loads: "texflushold" none, "texflushimask" the imask write
    // before the primitive, not GXTexModeSync, "copytexsync" a GXTexModeSync after EFB texture copies too:
    // gx_direct.h)
    b.tex_flush_old = title_flag(cfg, "texflushold", NULL) || getenv("WL_XB_TEXFLUSHOLD") != NULL;
    b.tex_flush_imask = title_flag(cfg, "texflushimask", NULL) || getenv("WL_XB_TEXFLUSHIMASK") != NULL;
    b.copy_tex_sync = title_flag(cfg, "copytexsync", NULL) || getenv("WL_XB_COPYTEXSYNC") != NULL;
    // ("d3d8refsold": wl_gx_direct_vertices_refs's vertices a vertex an iteration through the pipe read once, as
    // before; the default two an iteration with the pipe's address made in the loop: gx_direct.h, refs)
    b.refs_old = title_flag(cfg, "d3d8refsold", NULL) || host_switch("WL_XB_D3D8REFSOLD");
    if (b.refs_old) {
        WL_LOG_I(TAG, "GX the old ways: d3d8refsold (the vertices by reference a vertex an iteration)");
    }
    if (b.tex_flush_old || b.tex_flush_imask || b.copy_tex_sync) {
        WL_LOG_I(TAG, "GX texture flush:%s%s%s", b.tex_flush_old ? " texflushold" : "",
                 b.tex_flush_imask ? " texflushimask" : "", b.copy_tex_sync ? " copytexsync" : "");
    }
    if (b.pipe32 || b.copy_filter || b.restore_whole || b.tlut_always || b.regions_libogc || b.tex_whole ||
        b.arrays_always || b.tmem_shared || b.tmem_b || b.tmem_apart || b.init_libogc || b.frame_inv_old ||
        b.quad_dither_old || b.copy_clear_old || b.efb_format_old || b.copy_ia_old) {
        WL_LOG_I(TAG, "GX the old ways:%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s", b.pipe32 ? " gxpipe32" : "",
                 b.copy_filter ? " gxcopyfilter" : "", b.restore_whole ? " gxrestorewhole" : "",
                 b.tlut_always ? " gxtlutall" : "", b.regions_libogc ? " gxregions" : "",
                 b.tex_whole ? " gxtexload" : "", b.arrays_always ? " gxarrayall" : "",
                 b.tmem_shared ? " gxtmemshare" : "", b.tmem_b ? " gxtmemb" : "", b.tmem_apart ? " gxtmemapart" : "",
                 b.init_libogc ? " gxinitold" : "", b.frame_inv_old ? " gxframeinvold" : "",
                 b.quad_dither_old ? " quadditherold" : "", b.copy_clear_old ? " copyclearold" : "",
                 b.efb_format_old ? " efbfmtold" : "", b.copy_ia_old ? " copyiaold" : "");
    }
    if (b.no_textures || b.no_tlut || b.tlut_mem1 || b.max_draws != 0 || b.no_quads || b.no_z_restore ||
        b.no_copies || b.texcoord_gaps || b.late_z || b.vtx_inval) {
        WL_LOG_W(TAG, "GX bisection:%s%s%s max draws %u%s%s%s%s%s%s", b.no_textures ? " gxnotex" : "",
                 b.no_tlut ? " gxnotlut" : "", b.tlut_mem1 ? " gxtlutmem1" : "", (unsigned)b.max_draws,
                 b.no_quads ? " gxnoquad" : "", b.no_z_restore ? " gxnozrestore" : "",
                 b.no_copies ? " gxnocopy" : "", b.texcoord_gaps ? " gxtexgap" : "", b.late_z ? " gxlatez" : "",
                 b.vtx_inval ? " gxvtxinv" : "");
    }
    wl_gx_bisect_set(&b);
}

// The GPU's options from the title's folder: a file "noxf\" (or WL_XB_NO_XF on the host) keeps GX's
// transform unit out of the vertices, for an A/B on the console; the processor goes on with the next
// frame while GX draws (the caches keep what GX may still read one frame longer), and a file
// "nooverlap" (or WL_XB_NOOVERLAP) makes each frame's end wait for GX to finish it, as before (a
// file "overlap" or WL_XB_OVERLAP is still read, and does nothing). The static geometry's vertex
// arrays are kept for GX to read by index, 1 MB of them in the end of the textures' arena (a10 kept
// at most 843 KB on the Wii); a file "vcache" sets the KB (its text, 1024 when empty), a file
// "novcache" turns them off (WL_XB_VCACHE_KB on the host, 0 for off).
static void gpu_options(const WlXbTitleConfig *cfg) {
    char flag[WL_FS_PATH_MAX];
    bool no_xf, overlap;

    // earlier behaviours put back, for a bisection on the console (read once, before the guest runs):
    // files "oldapc", "oldyield", "oldvblank", "olddevpoint", "oldservice", "oldstall", "oldattn" (thread.h's WL_XB_COMPAT_*)
    // and "oldoccl" (occlusion queries counted by their area). The old yield is the default ("newyield" takes it away): a console run
    // showed no read gained by the new one. The new APC is (the same run: Halo's reads over 100 ms 354 -> 47).
    // The old vblanks are too (the same run: the smoothest a10, 14.6 fps against 12.5); "newvblank" owes them again.
    {
        static const struct {
            const char *name;
            uint32_t bit;
        } k_compat[] = {{"oldapc", WL_XB_COMPAT_OLDAPC},
                        {"oldyield", WL_XB_COMPAT_OLDYIELD},
                        {"oldvblank", WL_XB_COMPAT_OLDVBLANK},
                        {"olddevpoint", WL_XB_COMPAT_OLDDEVPOINT},
                        {"oldservice", WL_XB_COMPAT_OLDSERVICE},
                        {"oldstall", WL_XB_COMPAT_OLDSTALL},
                        {"oldattn", WL_XB_COMPAT_OLDATTN},
                        {"oldoccl", 0u},
                        {"oldtls", WL_XB_COMPAT_OLDTLS}};
        char in_force[128] = "";
        bool old_occl = false;
        g_xb_compat = WL_XB_COMPAT_OLDYIELD | WL_XB_COMPAT_OLDVBLANK;
        snprintf(flag, sizeof flag, "%s/newvblank", cfg->title_dir);
        if (wl_platform_fs_exists(flag)) {
            g_xb_compat &= ~WL_XB_COMPAT_OLDVBLANK;
        }
        snprintf(flag, sizeof flag, "%s/newyield", cfg->title_dir);
        if (wl_platform_fs_exists(flag)) {
            g_xb_compat &= ~WL_XB_COMPAT_OLDYIELD;
        }
#if !defined(__wii__)
        if (getenv("WL_XB_OLDDEVPOINT") != NULL) {
            g_xb_compat |= WL_XB_COMPAT_OLDDEVPOINT;
        }
        if (getenv("WL_XB_OLDSERVICE") != NULL) {
            g_xb_compat |= WL_XB_COMPAT_OLDSERVICE;
        }
        g_xb_compat |= getenv("WL_XB_OLDSTALL") != NULL ? WL_XB_COMPAT_OLDSTALL : 0u;
        g_xb_compat |= getenv("WL_XB_OLDATTN") != NULL ? WL_XB_COMPAT_OLDATTN : 0u;
        g_xb_compat |= getenv("WL_XB_OLDTLS") != NULL ? WL_XB_COMPAT_OLDTLS : 0u;
#endif
        for (size_t i = 0; i < sizeof k_compat / sizeof k_compat[0]; i++) {
            snprintf(flag, sizeof flag, "%s/%s", cfg->title_dir, k_compat[i].name);
            if (wl_platform_fs_exists(flag)) {
                g_xb_compat |= k_compat[i].bit;
                old_occl = old_occl || k_compat[i].bit == 0u;
            }
            if (k_compat[i].bit != 0u ? (g_xb_compat & k_compat[i].bit) != 0u : old_occl) {
                strncat(in_force, " ", sizeof in_force - strlen(in_force) - 1u);
                strncat(in_force, k_compat[i].name, sizeof in_force - strlen(in_force) - 1u);
            }
        }
        // The deterministic mode counts the occlusion queries by their area too (as "oldoccl"): a query's count is
        // written into guest memory for the title to read (Halo scales its flares and glows by it), and the depth it
        // is tested against is the GPU's own, the console's EFB on the Wii, none on the host (whose GX keeps no
        // depth: by area there anyway), so a deterministic Wii run read other counts than the host from the
        // first query on (frame 32) and drew another frame 33. Off: "detocclold" (WL_XB_DETOCCLOLD), the depth
        // test kept in the deterministic mode, as before 2026-10-30.
        if (wl_xb_deterministic() && !old_occl) {
            snprintf(flag, sizeof flag, "%s/detocclold", cfg->title_dir);
            bool keep = wl_platform_fs_exists(flag) || host_switch("WL_XB_DETOCCLOLD");
            if (!keep) {
                old_occl = true;
                WL_LOG_I(TAG, "deterministic: occlusion queries counted by their area (the GPU's depth is not the "
                              "same on every host; detocclold keeps it)");
            }
        }
        wl_xb_gpu_set_query_by_area(old_occl);
        // the render targets and the park in the textures' arena's free pieces first ("heaptargets":
        // the heap's alone, as before)
        snprintf(flag, sizeof flag, "%s/heaptargets", cfg->title_dir);
        if (wl_platform_fs_exists(flag)) {
            wl_xb_gpu_set_targets_on_heap(true);
            strncat(in_force, " heaptargets", sizeof in_force - strlen(in_force) - 1u);
        }
        // the FPSCR every thread starts with (hwcount.h, wl_fpscr_set_policy): FPSCR 0 (IEEE) on all,
        // "fpscrold" libogc's (NI 1 on the main thread only), "fpni" NI 1 on all (the SDK's)
        snprintf(flag, sizeof flag, "%s/fpscrold", cfg->title_dir);
        bool fp_old = wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/fpni", cfg->title_dir);
        bool fp_ni = wl_platform_fs_exists(flag);
#if !defined(__wii__)
        fp_old = fp_old || getenv("WL_XB_FPSCROLD") != NULL;
        fp_ni = fp_ni || getenv("WL_XB_FPNI") != NULL;
#endif
        wl_fpscr_set_policy(fp_old ? WL_FPSCR_OLD : fp_ni ? WL_FPSCR_NI : WL_FPSCR_IEEE);
        strncat(in_force, fp_old ? " fpscrold" : fp_ni ? " fpni" : "", sizeof in_force - strlen(in_force) - 1u);
        // the floating-point catcher (fpcatch.h), opt-in: "fpcatch" every guest thread's invalid operations
        // (FPSCR[VE] in the precise mode) named by site in the log, "fpcatchze" divisions by zero too; the
        // console's alone (the host's FP unit is not touched)
        snprintf(flag, sizeof flag, "%s/fpcatch", cfg->title_dir);
        bool fp_catch = wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/fpcatchze", cfg->title_dir);
        bool fp_catch_ze = wl_platform_fs_exists(flag);
        if (fp_catch || fp_catch_ze) {
            WlResult fr = wl_fpcatch_install(WL_FPCATCH_VE | (fp_catch_ze ? WL_FPCATCH_ZE : 0u));
            WL_LOG_W(TAG, "fpcatch: %s (invalid operations%s, the first %u of each site logged)",
                     fr == WL_OK ? "armed on guest threads" : wl_result_name(fr), fp_catch_ze ? " and x/0" : "",
                     (unsigned)WL_FPCATCH_PER_SITE);
        }
        // the GPU path under a known FPSCR (fpstate.h: the policy's, with fpcatch's enables; the caller's
        // put back after), "gpufpscrold" under the calling thread's as it is
        snprintf(flag, sizeof flag, "%s/gpufpscrold", cfg->title_dir);
        bool gpu_fp_old = wl_platform_fs_exists(flag);
#if !defined(__wii__)
        gpu_fp_old = gpu_fp_old || getenv("WL_XB_GPUFPSCROLD") != NULL;
#endif
        wl_xb_fpstate_set_guard(!gpu_fp_old);
        strncat(in_force, gpu_fp_old ? " gpufpscrold" : "", sizeof in_force - strlen(in_force) - 1u);
        // the FP unit's owner (wl/platform/fpowner.h; the console's alone, counted on its status line):
        // "fpownerold" leaves SPRG3 naming a thread that ended owning the unit (libogc's), "fpmsrold" leaves
        // an MSR[FP] written back stale on (the interrupts-off helper's and the DSI trampoline's race), and
        // "nofpwatch" stops the owner rule's 1 kHz decrementer check; "fpguard" (opt-in) runs the FPR
        // sentinel once a frame in the DSI slow path and at each status report
        bool fp_owner_old = title_flag(cfg, "fpownerold", NULL) || host_switch("WL_XB_FPOWNEROLD");
        bool fp_msr_old = title_flag(cfg, "fpmsrold", NULL) || host_switch("WL_XB_FPMSROLD");
        bool fp_nowatch = title_flag(cfg, "nofpwatch", NULL) || host_switch("WL_XB_NOFPWATCH");
        bool fp_guard = title_flag(cfg, "fpguard", NULL) || host_switch("WL_XB_FPGUARD");
        wl_fpowner_set_fix(!fp_owner_old);
        wl_fpowner_set_msr_fix(!fp_msr_old);
        wl_fpguard_set(fp_guard);
        WlResult fw = fp_nowatch ? WL_ERR_STATE : wl_fpowner_watch_start(1000u);
        strncat(in_force, fp_owner_old ? " fpownerold" : "", sizeof in_force - strlen(in_force) - 1u);
        strncat(in_force, fp_msr_old ? " fpmsrold" : "", sizeof in_force - strlen(in_force) - 1u);
        if (fp_nowatch || fp_guard || fw == WL_OK) {
            WL_LOG_I(TAG, "fp: owner rule watch %s, fpguard %s", fw == WL_OK ? "at 1 kHz" : fp_nowatch ? "off (nofpwatch)"
                     : wl_result_name(fw), fp_guard ? "on (once a frame in the DSI slow path, 200 us)" : "off");
        }
        WL_LOG_I(TAG, "old behaviours in force:%s", in_force[0] != '\0' ? in_force : " none");
    }

    snprintf(flag, sizeof flag, "%s/noxf", cfg->title_dir);
    no_xf = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    no_xf = no_xf || getenv("WL_XB_NO_XF") != NULL;
#endif
    wl_xb_gpu_set_transform_unit(!no_xf);
    // (a file "noxflight", or WL_XB_NO_XF_LIGHT on the host: the colours that are a light's dot
    // product made by the processor, the rest still on GX's transform unit; d40's shadows on the console)
    snprintf(flag, sizeof flag, "%s/noxflight", cfg->title_dir);
    no_xf = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    no_xf = no_xf || getenv("WL_XB_NO_XF_LIGHT") != NULL;
#endif
    wl_xb_gpu_set_transform_unit_light(!no_xf);
    // (a file "noxfskin", or WL_XB_NO_XF_SKIN on the host: a skinned model's d0 made by the processor,
    // not lit by GX from the normal its lit fused form sends; an A/B of GX's lighting on the console)
    snprintf(flag, sizeof flag, "%s/noxfskin", cfg->title_dir);
    no_xf = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    no_xf = no_xf || getenv("WL_XB_NO_XF_SKIN") != NULL;
#endif
    wl_xb_gpu_set_transform_unit_skin(!no_xf);
    // (a file "nofusedxf", or WL_XB_NO_FUSED_XF on the host: a draw whose position is GX's transform
    // unit's made the general way, not by its program's fused "x" form)
    snprintf(flag, sizeof flag, "%s/nofusedxf", cfg->title_dir);
    no_xf = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    no_xf = no_xf || getenv("WL_XB_NO_FUSED_XF") != NULL;
#endif
    wl_xb_gpu_set_fused_xf(!no_xf);
    // (a file "nodrawcuts", or WL_XB_NODRAWCUTS on the host: the GX backend's draw path without its cuts
    // of 2026-10-18, xbox/gpu/nv2a_gx.h's wl_nv2a_gx_set_draw_cuts)
    snprintf(flag, sizeof flag, "%s/nodrawcuts", cfg->title_dir);
    wl_nv2a_gx_set_draw_cuts(!wl_platform_fs_exists(flag));
    wl_nv2a_gx_set_switches(cfg->title_dir); // (nv2a_gx.h: "novcwait", ...)
    wl_xb_fpselftest_switches(cfg->title_dir); // (fpselftest.h: "fpselftest", the FP self-test at the boot and on the GPU thread)
    snprintf(flag, sizeof flag, "%s/nooverlap", cfg->title_dir);
    overlap = !wl_platform_fs_exists(flag);
#if !defined(__wii__)
    overlap = overlap && getenv("WL_XB_NOOVERLAP") == NULL;
#endif
    wl_xb_gpu_set_frame_overlap(overlap);
    uint32_t vcache_kb = vcache_kb_of(cfg);
    // (the arena guest_memory had for them, MEM1's; none: the end of the textures' arena, as before)
    wl_xb_gpu_set_vertex_cache(g_vcache_block_bytes == (vcache_kb << 10) ? g_vcache_block : NULL, vcache_kb << 10);
    // (no dcbt ahead of the vertex data and push buffer by default, with speculative bus access on:
    // "spdprefetchold" puts the dcbt back; the file "noprefetch" still turns it off)
    snprintf(flag, sizeof flag, "%s/noprefetch", cfg->title_dir);
    wl_xb_gpu_set_prefetch(spd_prefetch_old_of(cfg) && !wl_platform_fs_exists(flag));
    wl_xb_gpu_set_old_push(title_flag(cfg, "oldpush", NULL)); // (a file "oldpush": the pusher's loop as before)
    // (a file "holdgxlock": the guest lock kept through GX's waits, as before)
    bool hold_gx_lock = title_flag(cfg, "holdgxlock", NULL);
#if !defined(__wii__)
    hold_gx_lock = hold_gx_lock || getenv("WL_XB_HOLD_GX_LOCK") != NULL;
#endif
    wl_xb_gpu_set_hold_gx_lock(hold_gx_lock);
    // (a file "devfaultlock": the guest lock kept through a read back from a fault inside a device's
    // emulation, as before; by default the GPU's model is gated meanwhile: paging.c, nv2a_adapter.c)
    bool dev_fault_lock = title_flag(cfg, "devfaultlock", NULL) || host_switch("WL_XB_DEVFAULTLOCK");
    wl_xb_mem_set_device_gate_off(dev_fault_lock);
    if (dev_fault_lock) {
        WL_LOG_I(TAG, "devfaultlock: the guest lock kept through a device's page faults");
    }
    // (a file "kernfaultlock": the guest lock kept through a kernel call's read back of its guest
    // bytes, as before; by default the calls bring their pages in first with it given up: paging.c)
    bool kern_fault_lock = title_flag(cfg, "kernfaultlock", NULL) || host_switch("WL_XB_KERNFAULTLOCK");
    wl_xb_mem_set_kernel_touch_off(kern_fault_lock);
    if (kern_fault_lock) {
        WL_LOG_I(TAG, "kernfaultlock: the guest lock kept through the kernel calls' page faults");
    }
    // (a file "lazytex": every texture converted at its first draw, the old way, for an A/B on the console)
    snprintf(flag, sizeof flag, "%s/lazytex", cfg->title_dir);
    bool lazy_textures = wl_platform_fs_exists(flag);
#if !defined(__wii__)
    lazy_textures = lazy_textures || getenv("WL_XB_LAZYTEX") != NULL;
#endif
    wl_xb_gpu_set_texture_budget(lazy_textures ? 0u : (uint32_t)WL_XB_TEXTURE_FRAME_BUDGET);
    wl_xb_gpu_texture_options(cfg->title_dir); // ("texbudgetold", "texwaitold", "texarenaold", "heapfill")
    gx_bisect_options(cfg);
    tex_trace_option(cfg);
    wl_xb_gxfifo_options(cfg->title_dir); // ("gxfifo": the GX recording armed before GX starts, gxfifo.h)
    wl_memfast_options(cfg->title_dir); // (a file "oldcopy": newlib's memcpy & co., wl/platform/memfast.h)
    wl_platform_os_options(cfg->title_dir); // (the OS layer's: "semnomax", "nomiguard"; platform.h)
}

// The capture bench (bench.h) in place of the title: guest memory and the GPU as the title has
// them, then the replays; no image, kernel, devices or service thread.
static int bench_boot(const WlXbTitleConfig *cfg, const char *data_dir, const char *play) {
    void *texture_arena = NULL;
    uint32_t texture_bytes = 0;
    WlXbThread *boot = NULL;
    WL_LOG_I(TAG, "the capture bench: %s", play);
    WlResult r = guest_memory(cfg, data_dir, true, &texture_arena, &texture_bytes, &boot);
    if (r != WL_OK) {
        return r;
    }
    gpu_options(cfg);
    r = wl_xb_gpu_attach_nv2a(texture_arena, texture_bytes);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "the GPU: %s (the bench needs xbox/gpu's NV2A)", wl_result_name(r));
        return r;
    }
    g_boot_us = wl_platform_time_us();
    profile_arm(cfg->title_dir);
    int code = wl_xb_bench_run(play, cfg->title_dir);
    WL_LOG_I(TAG, "the capture bench ended with %d", code);
#if defined(__wii__)
    wl_platform_log_flush();
#endif
    return code;
}

// The play setting "sdspeed:<file>" (in the title folder, or a path with its device): the SD card's
// reads through libfat against reads straight from the card (wl_fs_speed_compare), in the log; no title.
static int sd_speed_boot(const char *title_dir, const char *file) {
    char path[WL_FS_PATH_MAX];
    snprintf(path, sizeof path, strchr(file, ':') != NULL ? "%s%s" : "%s/%s", strchr(file, ':') != NULL ? "" : title_dir,
             file);
    WlFsSpeedCompare c;
    WlResult r = wl_fs_speed_compare(path, &c);
    WL_LOG_I(TAG, "the SD speed test ended: %s", wl_result_name(r));
#if defined(__wii__)
    wl_platform_log_flush();
#endif
    return r == WL_OK ? 0 : 1;
}

// The play setting "sdwrite:<MB>": the SD card's write speed by command size through libfat and straight to the
// card (wl_fs_write_speed) on a file of <MB> MB made in the title folder and removed after, in the log; no title.
static int sd_write_boot(const char *title_dir, const char *mb) {
    char path[WL_FS_PATH_MAX];
    snprintf(path, sizeof path, "%s/sdwrite.bin", title_dir);
    unsigned n = (unsigned)strtoul(mb, NULL, 10);
    WlFsWriteSpeed w;
    WlResult r = wl_fs_write_speed(path, n != 0u ? n : 16u, &w);
    WL_LOG_I(TAG, "the SD write test ended: %s", wl_result_name(r));
#if defined(__wii__)
    wl_platform_fs_sd_report();
    wl_platform_log_flush();
#endif
    return r == WL_OK ? 0 : 1;
}

// The title's exit: how long the wind-down waits for the service thread to end and for the guest
// lock to come back (each), before it goes on without them.
#define EXIT_WAIT_MS 5000u

// What the runtime's own paths ran over the whole run (a deterministic run's are the same every
// time: compare builds by them): the safe points, the polls, the service thread's rounds, the
// device accesses.
static void runtime_counts_log(void) {
    WlXbThreadStats ts;
    WlXbServiceStats ss;
    WlXbMmioStats ms;
    wl_xb_thread_stats(&ts);
    wl_xb_service_stats(&ss);
    wl_xb_mmio_stats(&ms);
    WL_LOG_I(TAG, "runtime counts: %u safe points (%u quiet windows, %u yields), %u device points (%u in a quiet "
             "window, %u reads that returned at once; %u reads, %u writes), %u kernel calls, %u handoffs, %u waits, %u service waits spared",
             (unsigned)ts.safe_points, (unsigned)ts.quiet_windows, (unsigned)ts.safe_yields, (unsigned)ts.device_points,
             (unsigned)ts.quiet_device_points, (unsigned)ts.read_device_points, (unsigned)ms.reads, (unsigned)ms.writes, (unsigned)ts.kernel_calls, (unsigned)ts.handoffs,
             (unsigned)ts.waits, (unsigned)ts.service_spared);
    WL_LOG_I(TAG, "runtime counts: %u polls (%u asked the level sources, %u with work), %u services (%u rounds), "
             "%u vblanks, %u ticks run; the service thread %u rounds, %u took the lock",
             (unsigned)ss.polls, (unsigned)ss.level_scans, (unsigned)ss.polls_with_work, (unsigned)ss.services,
             (unsigned)ss.handler_runs, (unsigned)ss.vblanks, (unsigned)ss.ticks_run, (unsigned)ss.service_rounds,
             (unsigned)ss.service_thread_runs);
    wl_xb_mmio_log_hot(TAG, 8);
}

// libfat's cache of libdvm's 4 pages, as before 2026-11-01 (wl/platform/fs.h, WL_FS_SD_PAGES: 16): "sdpagesold",
// from the app's arguments alone (switch=sdpagesold; WL_XB_SDPAGESOLD on the host). The mount makes the cache before
// the title folder can be read, so a file "sdpagesold" there or netrun.txt's switch= cannot reach it (warned).
static bool sd_pages_option(const WlXbTitleConfig *cfg) {
    bool old =
        wl_xb_run_options_switch_given(cfg->arg_count, cfg->args, "sdpagesold") || host_switch("WL_XB_SDPAGESOLD");
    wl_platform_fs_sd_pages_set(old ? WL_FS_SD_PAGES_OLD : WL_FS_SD_PAGES);
    return old;
}

int wl_xb_boot_run(const WlXbTitleConfig *cfg) {
    if (cfg == NULL || cfg->title_dir == NULL) {
        return WL_ERR_ARG;
    }
    char data_dir[192], xbe_path[256], log_dir[192];
    snprintf(data_dir, sizeof data_dir, "%s", cfg->data_dir != NULL ? cfg->data_dir : "");
    if (cfg->data_dir == NULL) {
        snprintf(data_dir, sizeof data_dir, "%s/hdd", cfg->title_dir);
    }
    snprintf(xbe_path, sizeof xbe_path, "%s/%s", cfg->title_dir, cfg->xbe_name != NULL ? cfg->xbe_name : "default.xbe");

    // ---- platform: the card, the log ------------------------------------------------------------
#if defined(__wii__)
    WlResult mem_result = WL_OK; // logged once the log is open (it is not yet)
    if (!wl_mem_ready()) {
        // wl_mem takes only what its heaps need (MEM1's budgets and arenas): the rest stays
        // malloc's, for the guest's frames and the host-side buffers. Its default would claim both
        // regions whole and leave no room for the frame pools. The runtime's only users of wl_mem's
        // heaps are the GX FIFO, three thread stacks (the IO thread's 32 KB, the shutdown watch's
        // 16 KB, the audio thread's 24 KB) and the audio's DMA blocks (five of 4 KB at most): the
        // budgets are those with room to spare (the built-in ones, 4 MB of MEM1 and 4 MB of MEM2,
        // held 6.8 MB that nothing used, out of malloc's reach; the census logs each heap's peak:
        // over ~800 reports of the first title's levels (Halo) at most stack 25 KB, audio 5 KB, hot, frame and scene
        // 0, so their 512 KB of 2026-10 is now 144, and MEM1's rest, the frames', 496 KB more).
        static WlMemTagDef tags[WL_TAG_BUILTIN_COUNT];
        memcpy(tags, wl_mem_builtin_tags(), sizeof tags);
        tags[WL_TAG_STACK].budget = 96u << 10;
        tags[WL_TAG_HOT].budget = 0;
        tags[WL_TAG_AUDIO].budget = 48u << 10;
        tags[WL_TAG_NET].budget = 0;
        tags[WL_TAG_ASSET].budget = 0;
        tags[WL_TAG_AUDIO_BANK].budget = 0;
        tags[WL_TAG_IO].budget = 0;
        // (the GX FIFO keeps its 1 MB: console runs filled it to 1000 KB at a frame's end)
        WlMemConfig mcfg;
        wl_mem_config_default(&mcfg);
        mcfg.tags = tags;
        mcfg.tag_count = WL_TAG_BUILTIN_COUNT;
        // (the per-frame arenas and the scene stack are a game engine's; the runtime does not use
        // them: none)
        mcfg.frame_arena_size = 0;
        mcfg.scene_stack_size = 0;
        mcfg.claim[WL_MEM1] = WL_MEM_CLAIM_NEEDED;
        mcfg.claim[WL_MEM2] = WL_MEM_CLAIM_NEEDED;
        mem_result = wl_mem_init(&mcfg);
    }
    bool sd_pages_old = sd_pages_option(cfg); // (before the mount: it makes libfat's cache)
    wl_platform_fs_mount(WL_DEVICE_SD);
    if (cfg->log_dir == NULL) {
        snprintf(log_dir, sizeof log_dir, "%s/logs", cfg->title_dir);
    } else {
        snprintf(log_dir, sizeof log_dir, "%s", cfg->log_dir);
    }
    wl_platform_log_init(log_dir[0] != '\0' ? log_dir : NULL);
    if (mem_result != WL_OK || !wl_mem_ready()) {
        WL_LOG_E(TAG, "wl_mem_init: %s (ready %d): GX and the heaps that need it will not start",
                 wl_result_name(mem_result), (int)wl_mem_ready());
    }
    wl_platform_crash_report_install();
    if (wl_platform_mem2_code_bytes() != 0u) {
        // the title's code past MEM1's room, linked into MEM2 (xbox/cmake/XboxTitle.cmake): read in before
        // anything can call it, from beside the DOL (each SD card app's own) or else the title folder
        char beside[WL_FS_PATH_MAX], in_title[WL_FS_PATH_MAX];
        beside[0] = '\0';
        const char *p = cfg->program_path;
        size_t n = p != NULL ? strlen(p) : 0u;
        if (n > 4u && n < sizeof beside && strncmp(p, "sd:/", 4) == 0) {
            const char *dot = strrchr(p, '.');
            size_t stem = dot != NULL && strchr(dot, '/') == NULL ? (size_t)(dot - p) : n;
            snprintf(beside, sizeof beside, "%.*s.mem2", (int)stem, p);
        }
        snprintf(in_title, sizeof in_title, "%s/boot.mem2", cfg->title_dir);
        const char *paths[2] = {beside, in_title};
        if (wl_platform_mem2_code_load(paths, 2u) != WL_OK) {
            WL_LOG_E(TAG, "the title's MEM2 code (%u KB) is not loaded: put the build's <title>.mem2 beside the DOL "
                          "(as <dol name>.mem2) or in the title folder (as boot.mem2); stopping",
                     (unsigned)(wl_platform_mem2_code_bytes() >> 10));
            wl_platform_log_flush();
            return WL_ERR_NOT_FOUND;
        }
    }
    wl_sdk_ogc_options(cfg->title_dir); // (files "ogcgx", "ogcos", ...: libogc's calls back, wl/platform/sdk_ogc.h)
    wl_platform_video_init();
#else
    (void)log_dir;
    bool sd_pages_old = sd_pages_option(cfg);
    wl_platform_fs_mount(WL_DEVICE_SD);
#endif
    // ---- the run's options (runopts.h): the command line and netrun.txt choose the play setting and
    // flag files as if they were in the title folder; net= opens the remote log, which also sends
    // what the run writes in the title folder and its play folder
    WlXbRunOptions run;
    wl_xb_run_options_load(cfg->title_dir, cfg->arg_count, cfg->args, &run);
    if (WL_XB_LEAN) {
        wl_xb_run_options_lean(cfg->title_dir, &run); // (the lean build: the default diagnostics off, lean.h)
    }
    wl_xb_shotkey_run_name(run.name); // (every set named <run>_press_NN, <run>_auto_NN: shotkey.h)
    wl_xb_play_run_name(run.name);    // (every output too: <run>_profile<N>.txt, shots/<run>_<name>.wlss, ...: play.h)
    wl_tex_trace_name(wl_xb_play_run_prefix()); // (<run>_textrace-<N>.txt, whenever the trace starts)
    flightvideo_option(cfg); // (its ring's XFBs had now, the switches of the run's options seen, before the frames)
    if (run.net[0] != '\0') {
        wl_platform_log_init(NULL); // (the platform's sink feeds the stream; the host has not installed it)
        WlResult nr = wl_net_stream_open(run.net, run.name);
        if (nr == WL_OK) {
            (void)wl_net_stream_watch_files(cfg->title_dir, "play");
        } else {
            WL_LOG_E(TAG, "net=%s: %s", run.net, wl_result_name(nr));
        }
    }
    if (cfg->name != NULL) {
        WL_LOG_I(TAG, "title: %s", cfg->name); // (card_report.py's title tag)
    }
    WL_LOG_I(TAG, "title %s, data %s", xbe_path, data_dir);
    if (run.virtual_files > 0u || run.play[0] != '\0') {
        WL_LOG_I(TAG, "run options: %u files, play \"%s\"", (unsigned)run.virtual_files, run.play);
    }
    const char *play = run.play[0] != '\0' ? run.play : play_setting(cfg);
    // the SD card's files read through libfat alone, as before 2026-10-18 (platform.h): "oldsd"
    if (title_flag(cfg, "oldsd", NULL)) {
        wl_platform_fs_fast_set(false);
        WL_LOG_I(TAG, "oldsd: the SD card's files read through libfat alone");
    }
    if (sd_pages_old) {
        WL_LOG_I(TAG, "sdpagesold: libfat's cache of %u pages (libdvm's default)", (unsigned)wl_platform_fs_sd_pages());
    } else if (title_flag(cfg, "sdpagesold", NULL)) {
        WL_LOG_W(TAG, "sdpagesold: a file of the title folder comes after the mount: give it as the argument "
                      "switch=sdpagesold (libfat's cache keeps %u pages)",
                 (unsigned)wl_platform_fs_sd_pages());
    }
    // the SD card's driver shared unserialised, as before 2026-10-26 (platform.h): "sdlockold"
    if (title_flag(cfg, "sdlockold", NULL)) {
        wl_platform_fs_sd_serial_set(false);
        WL_LOG_I(TAG, "sdlockold: the SD card's driver shared unserialised");
    }
    // a handle that writes (the Z: slots, the swap file) read through libfat's cache, as before 2026-10-27
    // (wl/platform/fs.h): "sdwriterold"
    if (title_flag(cfg, "sdwriterold", NULL)) {
        wl_platform_fs_writer_direct_set(false);
        WL_LOG_I(TAG, "sdwriterold: files open for writing read through libfat's cache");
    }
    // no retry of a failed SD transfer and no reopen of a file after an I/O error, as before 2026-10-27
    // (wl/platform/fs.h): "sdretryold" (WL_XB_SDRETRYOLD on the host)
    if (title_flag(cfg, "sdretryold", NULL) || getenv("WL_XB_SDRETRYOLD") != NULL) {
        wl_platform_fs_retry_set(false);
        WL_LOG_I(TAG, "sdretryold: no retry of the card's transfers, no reopen after an I/O error");
    }
    // the guest's writes through libfat in 64 KB calls, none straight to the card, as before 2026-10-27
    // (wl/platform/fs.h, "Writes straight to the SD card"): "sdwriteold" (WL_XB_SDWRITEOLD on the host)
    if (title_flag(cfg, "sdwriteold", NULL) || getenv("WL_XB_SDWRITEOLD") != NULL) {
        wl_platform_fs_straight_write_set(false);
        WL_LOG_I(TAG, "sdwriteold: files written through libfat alone, 64 KB a call");
    }
    // a new file that grows written through libfat, a cluster a command, as before 2026-10-27 (wl/platform/fs.h,
    // "Growing files written ahead"): "sdgrowold" (WL_XB_SDGROWOLD on the host)
    if (title_flag(cfg, "sdgrowold", NULL) || getenv("WL_XB_SDGROWOLD") != NULL) {
        wl_platform_fs_grow_ahead_set(false);
        WL_LOG_I(TAG, "sdgrowold: growing files written through libfat, a cluster a command");
    }
    // only a new file that gives its length (a shot, a stream) grown ahead, the others through libfat
    // (wl/platform/fs.h, "Growing files written ahead"): "sdgrowexpected" (WL_XB_SDGROWEXPECTED on the host)
    if (title_flag(cfg, "sdgrowexpected", NULL) || getenv("WL_XB_SDGROWEXPECTED") != NULL) {
        wl_platform_fs_grow_all_set(false);
        WL_LOG_I(TAG, "sdgrowexpected: only files that give their length grown ahead");
    }
    // the card's calls at the calling thread's own priority, as before 2026-10-27 (wl/platform/fs.h, "The card's
    // calls raised"): "sdboostold" (WL_XB_SDBOOSTOLD on the host, whose threads are never raised)
    if (title_flag(cfg, "sdboostold", NULL) || getenv("WL_XB_SDBOOSTOLD") != NULL) {
        wl_platform_fs_boost_set(false);
        WL_LOG_I(TAG, "sdboostold: the card's calls at the calling thread's own priority");
    }
    wl_platform_fs_sd_report(); // (the SD volume's line, now that the log is open)
    // the log's writer as before 2026-10-27 (wl/platform/log_writer.h, "The lossless log"): its jobs before the
    // log's lines, a stream's chunks unbounded, identical lines and heap failures each written: "logwriterold"
    if (title_flag(cfg, "logwriterold", NULL) || getenv("WL_XB_LOGWRITEROLD") != NULL) {
        wl_platform_log_lossless_set(false);
        WL_LOG_I(TAG, "logwriterold: the log's writer runs its jobs first, streams take chunks as they go");
    }
    // the log's writer at its own priority (8, under the game's) and never asleep in a job, as before 2026-10-28
    // (wl/platform/log_writer.h, "The writer's processor time"): "writercpuold" (WL_XB_WRITERCPUOLD on the host)
    if (title_flag(cfg, "writercpuold", NULL) || getenv("WL_XB_WRITERCPUOLD") != NULL) {
        wl_platform_log_pace_set(false);
        WL_LOG_I(TAG, "writercpuold: the log's writer at its own priority, under the game's, never paced");
    }
    // the log's ring of 64 KB that drops the newest lines when a stalled card fills it, as before 2026-10-28
    // (wl/platform/log_writer.h, "The log's ring for a stalled card"): "logringold"; the default, 256 KB of the
    // heap's, had here before the guest's frames take the rest (console runs used at most 44 KB of the 1 MB they
    // had: "logring1m" keeps that 1 MB, the frames 768 KB fewer)
    if (title_flag(cfg, "logringold", NULL)) {
        WL_LOG_I(TAG, "logringold: the log's ring of 64 KB, the newest lines dropped when it is full");
    } else if (title_flag(cfg, "logring1m", NULL)) {
        WL_LOG_I(TAG, "logring1m: the log's ring of 1 MB, as before");
        wl_platform_log_ring_set(WL_LOG_RING_BYTES_OLD);
    } else {
        wl_platform_log_ring_set(WL_LOG_RING_BYTES);
    }
#if defined(__wii__)
    // large blocks (64 KB and more) freed go straight back to newlib, none kept for the next large
    // request, as before 2026-10-27 (wl/platform/heap_overflow.h, WlOverflowKeep): "heapkeepold"
    if (title_flag(cfg, "heapkeepold", NULL) && wl_heap_overflow_keep_set != NULL) {
        wl_heap_overflow_keep_set(false);
        WL_LOG_I(TAG, "heapkeepold: large blocks freed go back to newlib at once");
    }
#endif
    // the log, the pictures and the captures written by the thread that makes them, as before 2026-10-27
    // (wl/platform/log_writer.h): "syncwriteold"
    if (title_flag(cfg, "syncwriteold", NULL)) {
        wl_platform_log_writer_set(false);
        WL_LOG_I(TAG, "syncwriteold: the SD card's writes made by the threads that ask for them");
    }
    if (play != NULL && strncmp(play, "sdspeed:", 8) == 0) {
        return sd_speed_boot(cfg->title_dir, play + 8);
    }
    if (play != NULL && strncmp(play, "sdwrite:", 8) == 0) {
        return sd_write_boot(cfg->title_dir, play + 8);
    }
    if (wl_xb_bench_setting(play)) {
        return bench_boot(cfg, data_dir, play);
    }
    {
        char seeds[sizeof data_dir + 24];
        snprintf(seeds, sizeof seeds, "%s/recomp_seeds.json", data_dir);
        wl_xb_set_seed_file(seeds);
        // (the vertex programs drawn with, for the title's build to compile ahead of time)
        snprintf(seeds, sizeof seeds, "%s/vsh_programs.inc", data_dir);
        wl_xb_gpu_set_program_list(seeds);
    }

    // ---- the XBE's headers ----------------------------------------------------------------------
    WlPlatformFile *file = NULL;
    WlResult r = wl_platform_fs_open(xbe_path, WL_FILE_READ, &file);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "cannot open %s: %s", xbe_path, wl_result_name(r));
        return r;
    }
    uint64_t file_size = wl_platform_fs_size(file);
    uint32_t head_bytes = file_size < HEAD_BYTES ? (uint32_t)file_size : HEAD_BYTES;
    uint8_t *head = malloc(HEAD_BYTES);
    WlXbe *xbe = calloc(1, sizeof *xbe);
    if (head == NULL || xbe == NULL || wl_platform_fs_read_at(file, 0, head, head_bytes) != WL_OK) {
        WL_LOG_E(TAG, "cannot read %s", xbe_path);
        return WL_ERR_IO;
    }
    r = wl_xbe_parse(head, head_bytes, xbe);
    if (r == WL_ERR_RANGE && head_bytes >= 0x10Cu) {
        uint32_t need = wl_rd_le32(head + 0x108);
        uint8_t *bigger = need <= file_size ? realloc(head, need) : NULL;
        if (bigger != NULL && wl_platform_fs_read_at(file, 0, bigger, need) == WL_OK) {
            head = bigger;
            r = wl_xbe_parse(head, need, xbe);
        }
    }
    free(head);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "%s is not an XBE we can load: %s", xbe_path, wl_result_name(r));
        return r;
    }

    // ---- guest memory -------------------------------------------------------------------------------
    void *texture_arena = NULL;
    uint32_t texture_bytes = 0;
    WlXbThread *boot = NULL;
    r = guest_memory(cfg, data_dir, !cfg->gpu_stub, &texture_arena, &texture_bytes, &boot);
    if (r != WL_OK) {
        return r;
    }

    // ---- the image, the kernel, the devices -----------------------------------------------------
    // the sections' whole pages stay backed by the file (its x86 code is evicted without a swap
    // write and read from it again), so it stays open for the image's life
    r = wl_xbe_load_backed(xbe, read_file, file, file);
    if (r != WL_OK) {
        wl_platform_fs_close(file);
        return r;
    }
    apply_title_patches();
    WlXkConfig kc;
    wl_xk_config_default(&kc);
    kc.title_dir = cfg->title_dir;
    kc.data_dir = data_dir;
    kc.mounts = cfg->mounts;
    kc.mount_count = cfg->mount_count;
    kc.title_id = xbe->title_id;
    kc.inline_first_thread = cfg->inline_first_thread;
    kc.async_io_pending = cfg->async_io_pending;
    kc.trace_calls = cfg->trace_kernel_calls;
    {
        // a file "noreadahead" in the title's folder (WL_XB_NO_READAHEAD on the host): no host thread
        // reads a map ahead of the title's sequential reads, for an A/B of a level's first load
        char flag[WL_FS_PATH_MAX];
        snprintf(flag, sizeof flag, "%s/noreadahead", cfg->title_dir);
        kc.no_read_ahead = wl_platform_fs_exists(flag);
#if !defined(__wii__)
        kc.no_read_ahead = kc.no_read_ahead || getenv("WL_XB_NO_READAHEAD") != NULL;
#endif
        if (kc.no_read_ahead) {
            WL_LOG_I(TAG, "read-ahead: off");
        }
    }
    // "iopoolold" (WL_XB_IOPOOLOLD): each guest file I/O's buffer from the heap, as before 2026-10-27
    kc.io_pool_old = title_flag(cfg, "iopoolold", NULL) || host_switch("WL_XB_IOPOOLOLD");
    // "dirorderold" (WL_XB_DIRORDEROLD): a folder's listing in the device's order (FAT's on the card, the host's
    // file system's), as before 2026-10-30, not in name order (the deterministic Wii parted from the host at its boot)
    kc.dir_order_old = title_flag(cfg, "dirorderold", NULL) || host_switch("WL_XB_DIRORDEROLD");
    // "noslotruns" (WL_XB_NOSLOTRUNS): no line of a Z: cache file's clusters on the card at its open and at the
    // run's end (each reads the file's FAT chain: a few sectors through libdvm's cache)
    kc.slot_runs_off = title_flag(cfg, "noslotruns", NULL) || host_switch("WL_XB_NOSLOTRUNS");
    // "sidecarold" (WL_XB_SIDECAROLD): every sparse file's sidecar looked for and removed on the card, as before
    // 2026-11-01, not the missing ones remembered (each a path walk: 198 of 210 looks of a run's first minute missed)
    kc.sidecar_old = title_flag(cfg, "sidecarold", NULL) || host_switch("WL_XB_SIDECAROLD");
    // "libmold" (WL_XB_LIBMOLD): the recompiled code's sin, cos, tan, atan2 and log2 the C library's (newlib on the
    // Wii, glibc on the host), as before 2026-10-30, not detmath.h's (the same bits on both)
    wl_xb_detmath_set_old(title_flag(cfg, "libmold", NULL) || host_switch("WL_XB_LIBMOLD"));
    if (wl_xb_detmath_old()) {
        WL_LOG_I(TAG, "libmold: the transcendentals the C library's");
    }
    // "fdivnanold" (WL_XB_FDIVNANOLD): an invalid division in the recompiled code (0 / 0) gives the host's NaN, as
    // before 2026-10-30 (the Wii's has its sign clear: 0x7FC00000 in the guest's memory where the Xbox has 0xFFC00000;
    // a lockstep run parted over Halo's decayed floats), not x86's
    wl_xb_detmath_set_fdiv_host_nan(title_flag(cfg, "fdivnanold", NULL) || host_switch("WL_XB_FDIVNANOLD"));
    if (wl_xb_detmath_fdiv_host_nan()) {
        WL_LOG_I(TAG, "fdivnanold: an invalid division gives the host's NaN");
    }
    if (cfg->kernel_config != NULL) {
        cfg->kernel_config(&kc, cfg->user);
    }
    r = wl_xk_init(&kc);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "kernel: %s", wl_result_name(r));
        return r;
    }
    uint32_t thunks = 0;
    r = wl_xbe_resolve_thunks(xbe, wl_xk_resolve, NULL, cfg->ordinal_remap, cfg->ordinal_remap_count,
                              cfg->thunk_look_behind, &thunks);
    if (r != WL_OK) {
        return r;
    }
    // the controller ports (the host's controllers on the Wii) before the USB frame tick reads them
#if defined(__wii__)
    wl_xb_input_reset(true);
#else
    wl_xb_input_reset(false);
#endif
    wl_xb_service_add_vblank_hook(input_vblank, NULL);
    {
        // device pages read as memory (mmio.h's mirrors: PFB's, the APU front end's), on unless a file
        // "nommiomirror" (WL_XB_NOMMIOMIRROR on the host); WL_XB_MMIO_CHECK=1 on the host keeps every
        // read the device's and compares it with the copy (the status line's "mirror check")
        char flag[sizeof data_dir + 32];
        snprintf(flag, sizeof flag, "%s/nommiomirror", cfg->title_dir);
        bool off = wl_platform_fs_exists(flag), check = false;
#if !defined(__wii__)
        off = off || getenv("WL_XB_NOMMIOMIRROR") != NULL;
        check = getenv("WL_XB_MMIO_CHECK") != NULL;
#endif
        wl_xb_mmio_set_mirrors(!off, check);
        if (off) {
            WL_LOG_I(TAG, "nommiomirror: every device register read through its fault");
        }
    }
    wl_xb_devices_register_mcpx();
    // A title's approximations (the d3d8 route's GX versions of what a vertex program computes, the APU's cheaper
    // mix) are approved one title at a time, judged on that title (Halo's are approved): off unless the
    // title's setup turns them on (WlXbTitleConfig.approximations, boot.h). The title folder's "approx" file
    // (WL_XB_APPROX=1) tries them on a title that has not; "noapprox" (WL_XB_NOAPPROX=1) turns them off on one that has.
    const bool approx = (cfg->approximations || title_flag(cfg, "approx", NULL) || host_switch("WL_XB_APPROX")) &&
                        !title_flag(cfg, "noapprox", NULL) && !host_switch("WL_XB_NOAPPROX");
    WL_LOG_I(TAG, "approximations: %s (%s)", approx ? "on" : "off",
             cfg->approximations ? "the title's" : "not the title's: the approx file or WL_XB_APPROX=1 tries them");
    WlXbAudioConfig audio;
    wl_xb_audio_config_default(&audio);
    audio.apu_exact = audio.apu_exact || !approx; // (the APU's approximations: apuapprox, apuapprox3's half rate)
    audio.off = audio.off || cfg->audio_off;
    {
        // a file "noaudio" in the title's folder turns the models off too, for an A/B on the console
        char flag[sizeof data_dir + 32];
        snprintf(flag, sizeof flag, "%s/noaudio", cfg->title_dir);
        if (wl_platform_fs_exists(flag)) {
            audio.off = true;
            WL_LOG_I(TAG, "audio: off (%s)", flag);
        }
        // a file "apuplain": the APU model's first code paths (the same sound, slower), for an A/B
        snprintf(flag, sizeof flag, "%s/apuplain", cfg->title_dir);
        audio.apu_plain = audio.apu_plain || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apuold", cfg->title_dir); // the APU's paths before d3d8/fps
        audio.apu_old = audio.apu_old || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apu2old", cfg->title_dir); // the APU's paths before d3d8/fps-apu2
        audio.apu2_old = audio.apu2_old || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apu3old", cfg->title_dir); // the APU's frames one at a time (d3d8/fps-apu3)
        audio.apu3_old = audio.apu3_old || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apuexact", cfg->title_dir); // the APU's exact mix (d3d8/fps-apuapprox)
        audio.apu_exact = audio.apu_exact || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apuapprox2old", cfg->title_dir); // the APU's windows before d3d8/fps-apuapprox2
        audio.apu_approx2_old = audio.apu_approx2_old || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apuapprox3old", cfg->title_dir); // the APU's windows before d3d8/fps-apuapprox3
        audio.apu_approx3_old = audio.apu_approx3_old || wl_platform_fs_exists(flag);
        snprintf(flag, sizeof flag, "%s/apu4old", cfg->title_dir); // the APU's windows before d3d8/fps-apu4
        audio.apu4_old = audio.apu4_old || wl_platform_fs_exists(flag);
        audio.platform_old |= wl_xb_audio_old_switches(cfg->title_dir); // the output's SDK rules' off switches
    }
    r = wl_xb_audio_attach(&audio);
    if (r != WL_OK && r != WL_ERR_UNSUPPORTED) {
        WL_LOG_W(TAG, "audio: %s (the title runs silent)", wl_result_name(r));
    }
    gpu_options(cfg);
    // Direct3D 8 replaced (xbox/d3d8, off by default): the title folder's "d3d8" file or WL_XB_D3D8=1. Its device
    // has the textures' arena and xbox/gpu's model only the NV2A's registers ("d3d8heap", WL_XB_D3D8HEAP: the
    // device on the heap and the model whole, as before)
    bool d3d8 = (title_flag(cfg, "d3d8", NULL) || host_switch("WL_XB_D3D8")) && wl_d3d8_guest_enable != NULL &&
                &wl_d3d8_binding != NULL;
    if (d3d8 && !title_flag(cfg, "d3d8heap", NULL) && !host_switch("WL_XB_D3D8HEAP") && wl_d3d8_guest_prepare != NULL &&
        wl_d3d8_guest_prepare(&wl_d3d8_binding, texture_arena, texture_bytes) == 0) {
        wl_xb_gpu_set_registers_only(true);
        if (wl_d3d8_guest_vertex_arena != NULL && g_vcache_block != NULL) {
            // (the vertex arena xbox/gpu's model would have drawn from, which it does not when it keeps to the
            // registers: the replacement's vertex buffers kept as GX's arrays)
            wl_d3d8_guest_vertex_arena(g_vcache_block, g_vcache_block_bytes);
        }
        texture_arena = NULL;
        texture_bytes = 0;
    }
    if (d3d8 && wl_d3d8_guest_retire_old != NULL && (title_flag(cfg, "d3d8retireold", NULL) || host_switch("WL_XB_D3D8RETIREOLD"))) { wl_d3d8_guest_retire_old(); }
    if (d3d8 && wl_d3d8_guest_same_address != NULL && (title_flag(cfg, "d3d8sameaddr", NULL) || host_switch("WL_XB_D3D8SAMEADDR"))) { wl_d3d8_guest_same_address(); }
    if (d3d8 && wl_d3d8_guest_vblank_old != NULL && (title_flag(cfg, "d3d8vblankold", NULL) || host_switch("WL_XB_D3D8VBLANKOLD"))) { wl_d3d8_guest_vblank_old(); }
    if (d3d8 && wl_d3d8_guest_event_hook != NULL) { wl_d3d8_guest_event_hook(wl_xk_event_set); }
    if (d3d8 && wl_d3d8_guest_fetch_old != NULL && (title_flag(cfg, "d3d8fetchold", NULL) || host_switch("WL_XB_D3D8FETCHOLD"))) { wl_d3d8_guest_fetch_old(); }
    if (d3d8 && wl_d3d8_guest_state_old != NULL && (title_flag(cfg, "d3d8stateold", NULL) || host_switch("WL_XB_D3D8STATEOLD"))) { wl_d3d8_guest_state_old(); }
    if (d3d8 && wl_d3d8_guest_state2_old != NULL && (title_flag(cfg, "d3d8state2old", NULL) || host_switch("WL_XB_D3D8STATE2OLD"))) { wl_d3d8_guest_state2_old(); }
    if (d3d8 && wl_d3d8_guest_vsh_old != NULL && (title_flag(cfg, "d3d8vshold", NULL) || host_switch("WL_XB_D3D8VSHOLD"))) { wl_d3d8_guest_vsh_old(); }
    if (d3d8 && wl_d3d8_guest_batch_old != NULL && (title_flag(cfg, "d3d8batchold", NULL) || host_switch("WL_XB_D3D8BATCHOLD"))) { wl_d3d8_guest_batch_old(); }
    if (d3d8 && wl_d3d8_guest_draw_old != NULL && (title_flag(cfg, "d3d8drawold", NULL) || host_switch("WL_XB_D3D8DRAWOLD"))) { wl_d3d8_guest_draw_old(); }
    if (d3d8 && wl_d3d8_guest_vsh2_old != NULL && (title_flag(cfg, "d3d8vsh2old", NULL) || host_switch("WL_XB_D3D8VSH2OLD"))) { wl_d3d8_guest_vsh2_old(); }
    if (d3d8 && wl_d3d8_guest_vbcache != NULL) {
        // (vertex buffers kept as GX's arrays: "d3d8vbcacheold" / WL_XB_D3D8VBCACHEOLD=1 off; "d3d8vbcachekb" holding
        // a number / WL_XB_D3D8VBCACHEKB=N their budget in KB)
        uint32_t kb = 0;
#if !defined(__wii__)
        const char *kb_env = getenv("WL_XB_D3D8VBCACHEKB");
#endif
        if (title_flag(cfg, "d3d8vbcacheold", NULL) || host_switch("WL_XB_D3D8VBCACHEOLD")) {
            wl_d3d8_guest_vbcache(0);
        } else if (title_flag(cfg, "d3d8vbcachekb", &kb) && kb != 0) {
            wl_d3d8_guest_vbcache(kb);
        }
#if !defined(__wii__)
        else if (kb_env != NULL && strtoul(kb_env, NULL, 10) != 0) {
            wl_d3d8_guest_vbcache((uint32_t)strtoul(kb_env, NULL, 10));
        }
#endif
    }
    if (d3d8 && wl_d3d8_guest_skin_old != NULL && (title_flag(cfg, "d3d8skinold", NULL) || host_switch("WL_XB_D3D8SKINOLD"))) { wl_d3d8_guest_skin_old(); }
    if (d3d8 && wl_d3d8_guest_overlap_old != NULL && (title_flag(cfg, "d3d8overlapold", NULL) || host_switch("WL_XB_D3D8OVERLAPOLD"))) { wl_d3d8_guest_overlap_old(); }
    if (d3d8 && wl_d3d8_guest_combine2_old != NULL && (title_flag(cfg, "d3d8combine2old", NULL) || host_switch("WL_XB_D3D8COMBINE2OLD"))) { wl_d3d8_guest_combine2_old(); }
    if (d3d8 && wl_d3d8_guest_drawself_old != NULL && (title_flag(cfg, "d3d8drawselfold", NULL) || host_switch("WL_XB_D3D8DRAWSELFOLD"))) { wl_d3d8_guest_drawself_old(); }
    if (d3d8 && wl_d3d8_guest_vsh3_old != NULL && (title_flag(cfg, "d3d8vsh3old", NULL) || host_switch("WL_XB_D3D8VSH3OLD"))) { wl_d3d8_guest_vsh3_old(); }
    if (d3d8 && wl_d3d8_guest_sync_old != NULL && (title_flag(cfg, "d3d8syncold", NULL) || host_switch("WL_XB_D3D8SYNCOLD"))) { wl_d3d8_guest_sync_old(); }
    if (d3d8 && wl_d3d8_guest_skintex_old != NULL && (title_flag(cfg, "d3d8skintexold", NULL) || host_switch("WL_XB_D3D8SKINTEXOLD"))) { wl_d3d8_guest_skintex_old(); }
    if (d3d8 && wl_d3d8_guest_psh3_old != NULL && (title_flag(cfg, "d3d8psh3old", NULL) || host_switch("WL_XB_D3D8PSH3OLD"))) { wl_d3d8_guest_psh3_old(); }
    if (d3d8 && wl_d3d8_guest_light_old != NULL && (title_flag(cfg, "d3d8lightold", NULL) || host_switch("WL_XB_D3D8LIGHTOLD"))) { wl_d3d8_guest_light_old(); }
    if (title_flag(cfg, "gxshadowold", NULL) || host_switch("WL_XB_GXSHADOWOLD")) { wl_gx_shadow_set_old(true); WL_LOG_I(TAG, "gxshadowold: GX's shadows compared by memcmp, the copies as before"); }
    if (d3d8 && wl_d3d8_guest_glue2_old != NULL && (title_flag(cfg, "d3d8glue2old", NULL) || host_switch("WL_XB_D3D8GLUE2OLD"))) { wl_d3d8_guest_glue2_old(); }
    if (d3d8 && wl_d3d8_guest_fetchcache != NULL) {
        // (vertex buffers' converted inputs kept: "d3d8fetchcacheold" / WL_XB_D3D8FETCHCACHEOLD=1 off;
        // "d3d8fetchcachekb" holding a number / WL_XB_D3D8FETCHCACHEKB=N their budget in KB)
        uint32_t kb = 0;
#if !defined(__wii__)
        const char *kb_env = getenv("WL_XB_D3D8FETCHCACHEKB");
#endif
        if (title_flag(cfg, "d3d8fetchcacheold", NULL) || host_switch("WL_XB_D3D8FETCHCACHEOLD")) {
            wl_d3d8_guest_fetchcache(0);
        } else if (title_flag(cfg, "d3d8fetchcachekb", &kb) && kb != 0) {
            wl_d3d8_guest_fetchcache(kb);
        }
#if !defined(__wii__)
        else if (kb_env != NULL && strtoul(kb_env, NULL, 10) != 0) {
            wl_d3d8_guest_fetchcache((uint32_t)strtoul(kb_env, NULL, 10));
        }
#endif
    }
    if (d3d8 && wl_d3d8_guest_ffpath_old != NULL && (title_flag(cfg, "d3d8ffold", NULL) || host_switch("WL_XB_D3D8FFOLD"))) { wl_d3d8_guest_ffpath_old(); }
    if (d3d8 && wl_d3d8_guest_plan_old != NULL && (title_flag(cfg, "d3d8planold", NULL) || host_switch("WL_XB_D3D8PLANOLD"))) { wl_d3d8_guest_plan_old(); }
    if (d3d8 && wl_d3d8_guest_texmem_old != NULL && (title_flag(cfg, "d3d8texmemold", NULL) || host_switch("WL_XB_D3D8TEXMEMOLD"))) { wl_d3d8_guest_texmem_old(); }
    if (d3d8 && wl_d3d8_guest_approxenv_old != NULL && (!approx || title_flag(cfg, "d3d8approxenvold", NULL) || host_switch("WL_XB_D3D8APPROXENVOLD"))) { wl_d3d8_guest_approxenv_old(); }
    if (d3d8 && wl_d3d8_guest_approxskin_old != NULL && (!approx || title_flag(cfg, "d3d8approxskinold", NULL) || host_switch("WL_XB_D3D8APPROXSKINOLD"))) { wl_d3d8_guest_approxskin_old(); }
    if (d3d8 && wl_d3d8_guest_spheremap_old != NULL && (!approx || title_flag(cfg, "d3d8spheremapold", NULL) || host_switch("WL_XB_D3D8SPHEREMAPOLD"))) { wl_d3d8_guest_spheremap_old(); }
    if (d3d8 && wl_d3d8_guest_particles_old != NULL && (title_flag(cfg, "d3d8particlesold", NULL) || host_switch("WL_XB_D3D8PARTICLESOLD"))) { wl_d3d8_guest_particles_old(); }
    if (d3d8 && wl_d3d8_guest_skinkeys_old != NULL && (!approx || title_flag(cfg, "d3d8skinkeysold", NULL) || host_switch("WL_XB_D3D8SKINKEYSOLD"))) { wl_d3d8_guest_skinkeys_old(); }
    if (d3d8 && wl_d3d8_guest_skinrest_old != NULL && (!approx || title_flag(cfg, "d3d8skinrestold", NULL) || host_switch("WL_XB_D3D8SKINRESTOLD"))) { wl_d3d8_guest_skinrest_old(); }
    if (d3d8 && wl_d3d8_guest_litplan_old != NULL && (title_flag(cfg, "d3d8litplanold", NULL) || host_switch("WL_XB_D3D8LITPLANOLD"))) { wl_d3d8_guest_litplan_old(); }
    if (d3d8 && wl_d3d8_guest_drawoh2_old != NULL && (title_flag(cfg, "d3d8drawoh2old", NULL) || host_switch("WL_XB_D3D8DRAWOH2OLD"))) { wl_d3d8_guest_drawoh2_old(); }
    if (d3d8 && wl_d3d8_guest_vbmem_old != NULL && (title_flag(cfg, "d3d8vbmemold", NULL) || host_switch("WL_XB_D3D8VBMEMOLD"))) { wl_d3d8_guest_vbmem_old(); }
    if (d3d8 && wl_d3d8_guest_rigidskin_old != NULL && (!approx || title_flag(cfg, "d3d8rigidskinold", NULL) || host_switch("WL_XB_D3D8RIGIDSKINOLD"))) { wl_d3d8_guest_rigidskin_old(); }
    if (d3d8 && wl_d3d8_guest_skinarrays_old != NULL && (title_flag(cfg, "d3d8skinarraysold", NULL) || host_switch("WL_XB_D3D8SKINARRAYSOLD"))) { wl_d3d8_guest_skinarrays_old(); }
    if (d3d8 && wl_d3d8_guest_combine3_old != NULL && (title_flag(cfg, "d3d8combine3old", NULL) || host_switch("WL_XB_D3D8COMBINE3OLD"))) { wl_d3d8_guest_combine3_old(); }
    if (d3d8 && wl_d3d8_guest_fetch3_old != NULL && (title_flag(cfg, "d3d8fetch3old", NULL) || host_switch("WL_XB_D3D8FETCH3OLD"))) { wl_d3d8_guest_fetch3_old(); }
    if (d3d8 && wl_d3d8_guest_planmemo_old != NULL && (title_flag(cfg, "d3d8planmemoold", NULL) || host_switch("WL_XB_D3D8PLANMEMOOLD"))) { wl_d3d8_guest_planmemo_old(); }
    if (d3d8 && wl_d3d8_guest_glue3_old != NULL && (title_flag(cfg, "d3d8glue3old", NULL) || host_switch("WL_XB_D3D8GLUE3OLD"))) { wl_d3d8_guest_glue3_old(); }
    if (d3d8 && wl_d3d8_guest_dlist_old != NULL && (title_flag(cfg, "d3d8dlistold", NULL) || host_switch("WL_XB_D3D8DLISTOLD"))) { wl_d3d8_guest_dlist_old(); }
    if (d3d8 && wl_d3d8_guest_psq_old != NULL && (title_flag(cfg, "d3d8psqold", NULL) || host_switch("WL_XB_D3D8PSQOLD"))) { wl_d3d8_guest_psq_old(); }
    if (d3d8 && wl_d3d8_guest_vtx2_old != NULL && (title_flag(cfg, "d3d8vtx2old", NULL) || host_switch("WL_XB_D3D8VTX2OLD"))) { wl_d3d8_guest_vtx2_old(); }
    if (d3d8 && wl_d3d8_guest_fetchexp_old != NULL && (title_flag(cfg, "d3d8fetchexpold", NULL) || host_switch("WL_XB_D3D8FETCHEXPOLD"))) { wl_d3d8_guest_fetchexp_old(); }
    if (d3d8 && wl_d3d8_guest_slice_old != NULL && (title_flag(cfg, "d3d8sliceold", NULL) || host_switch("WL_XB_D3D8SLICEOLD"))) { wl_d3d8_guest_slice_old(); }
    if (d3d8 && wl_d3d8_guest_drawoh3_old != NULL && (title_flag(cfg, "d3d8drawoh3old", NULL) || host_switch("WL_XB_D3D8DRAWOH3OLD"))) { wl_d3d8_guest_drawoh3_old(); }
    if (d3d8 && wl_d3d8_guest_watchask_old != NULL && (title_flag(cfg, "d3d8watchaskold", NULL) || host_switch("WL_XB_D3D8WATCHASKOLD"))) { wl_d3d8_guest_watchask_old(); }
    if (d3d8 && wl_d3d8_guest_ffcolor_old != NULL && (title_flag(cfg, "d3d8ffcolorold", NULL) || host_switch("WL_XB_D3D8FFCOLOROLD"))) { wl_d3d8_guest_ffcolor_old(); }
    if (d3d8 && wl_d3d8_guest_evictroom_old != NULL && (title_flag(cfg, "d3d8evictroomold", NULL) || host_switch("WL_XB_D3D8EVICTROOMOLD"))) { wl_d3d8_guest_evictroom_old(); }
    if (d3d8 && wl_d3d8_guest_pv3_old != NULL && (title_flag(cfg, "d3d8pv3old", NULL) || host_switch("WL_XB_D3D8PV3OLD"))) { wl_d3d8_guest_pv3_old(); }
    if (d3d8 && wl_d3d8_guest_modes_old != NULL && (title_flag(cfg, "d3d8modesold", NULL) || host_switch("WL_XB_D3D8MODESOLD"))) { wl_d3d8_guest_modes_old(); }
    if (d3d8 && wl_d3d8_guest_push_old != NULL && (title_flag(cfg, "d3d8pushold", NULL) || host_switch("WL_XB_D3D8PUSHOLD"))) { wl_d3d8_guest_push_old(); }
    if (d3d8 && wl_d3d8_guest_sb_old != NULL && (title_flag(cfg, "d3d8sbold", NULL) || host_switch("WL_XB_D3D8SBOLD"))) { wl_d3d8_guest_sb_old(); }
    if (d3d8 && wl_d3d8_guest_stencil2_old != NULL && (title_flag(cfg, "d3d8stencil2old", NULL) || host_switch("WL_XB_D3D8STENCIL2OLD"))) { wl_d3d8_guest_stencil2_old(); }
    if (d3d8 && wl_d3d8_guest_sb_lights_old != NULL && (title_flag(cfg, "d3d8sblightsold", NULL) || host_switch("WL_XB_D3D8SBLIGHTSOLD"))) { wl_d3d8_guest_sb_lights_old(); }
    if (d3d8 && wl_d3d8_guest_vbroom_old != NULL && (title_flag(cfg, "d3d8vbroomold", NULL) || host_switch("WL_XB_D3D8VBROOMOLD"))) { wl_d3d8_guest_vbroom_old(); }
    if (d3d8 && wl_d3d8_guest_modes_old != NULL && (title_flag(cfg, "d3d8modesold", NULL) || host_switch("WL_XB_D3D8MODESOLD"))) { wl_d3d8_guest_modes_old(); }
    if (d3d8 && wl_d3d8_guest_stencilcount_old != NULL && (title_flag(cfg, "d3d8stencilcountold", NULL) || host_switch("WL_XB_D3D8STENCILCOUNTOLD"))) { wl_d3d8_guest_stencilcount_old(); }
    if (d3d8 && wl_d3d8_guest_modes_old != NULL && (title_flag(cfg, "d3d8modesold", NULL) || host_switch("WL_XB_D3D8MODESOLD"))) { wl_d3d8_guest_modes_old(); }
    if (d3d8 && wl_d3d8_guest_watchask_old != NULL && (title_flag(cfg, "d3d8watchaskold", NULL) || host_switch("WL_XB_D3D8WATCHASKOLD"))) { wl_d3d8_guest_watchask_old(); }
    if (d3d8 && wl_d3d8_guest_nulltex_old != NULL && (title_flag(cfg, "d3d8nulltexold", NULL) || host_switch("WL_XB_D3D8NULLTEXOLD"))) { wl_d3d8_guest_nulltex_old(); }
    if (d3d8 && wl_d3d8_guest_parkwhole_old != NULL && (title_flag(cfg, "d3d8parkwholeold", NULL) || host_switch("WL_XB_D3D8PARKWHOLEOLD"))) { wl_d3d8_guest_parkwhole_old(); }
    if (d3d8 && wl_d3d8_guest_efbtarget_old != NULL && (title_flag(cfg, "d3d8efbtargetold", NULL) || host_switch("WL_XB_D3D8EFBTARGETOLD"))) { wl_d3d8_guest_efbtarget_old(); }
    if (d3d8 && wl_d3d8_guest_destroy_old != NULL && (title_flag(cfg, "d3d8destroyold", NULL) || host_switch("WL_XB_D3D8DESTROYOLD"))) { wl_d3d8_guest_destroy_old(); }
    if (d3d8 && wl_d3d8_guest_rtview_old != NULL && (title_flag(cfg, "d3d8rtviewold", NULL) || host_switch("WL_XB_D3D8RTVIEWOLD"))) { wl_d3d8_guest_rtview_old(); }
    if (d3d8 && wl_d3d8_guest_glue4_old != NULL && (title_flag(cfg, "d3d8glue4old", NULL) || host_switch("WL_XB_D3D8GLUE4OLD"))) { wl_d3d8_guest_glue4_old(); wl_gx_shadow_set_inline(false); WL_LOG_I(TAG, "d3d8glue4old: the bridge's flags tested one by one, GX's setters' shadows compared by a call, as before"); }
    if (d3d8 && wl_d3d8_guest_pb_old != NULL && (title_flag(cfg, "d3d8pbold", NULL) || host_switch("WL_XB_D3D8PBOLD"))) { wl_d3d8_guest_pb_old(); }
    if (d3d8 && wl_d3d8_guest_ltcgsync_old != NULL && (title_flag(cfg, "d3d8ltcgsyncold", NULL) || host_switch("WL_XB_D3D8LTCGSYNCOLD"))) { wl_d3d8_guest_ltcgsync_old(); }
    if (d3d8 && wl_d3d8_guest_stencilcount2_old != NULL && (title_flag(cfg, "d3d8stencilcount2old", NULL) || host_switch("WL_XB_D3D8STENCILCOUNT2OLD"))) { wl_d3d8_guest_stencilcount2_old(); }
    if (d3d8 && wl_d3d8_guest_sphere2_old != NULL && (!approx || title_flag(cfg, "d3d8sphere2old", NULL) || host_switch("WL_XB_D3D8SPHERE2OLD"))) { wl_d3d8_guest_sphere2_old(); }
    if (d3d8 && wl_d3d8_guest_skin3_old != NULL && (title_flag(cfg, "d3d8skin3old", NULL) || host_switch("WL_XB_D3D8SKIN3OLD"))) { wl_d3d8_guest_skin3_old(); }
    if (d3d8 && wl_d3d8_guest_draw4_old != NULL && (title_flag(cfg, "d3d8draw4old", NULL) || host_switch("WL_XB_D3D8DRAW4OLD"))) { wl_d3d8_guest_draw4_old(); }
    if (d3d8 && wl_d3d8_guest_copyrects_old != NULL && (title_flag(cfg, "d3d8copyrectsold", NULL) || host_switch("WL_XB_D3D8COPYRECTSOLD"))) { wl_d3d8_guest_copyrects_old(); }
    if (d3d8 && wl_d3d8_guest_pshandle_old != NULL && (title_flag(cfg, "d3d8pshandleold", NULL) || host_switch("WL_XB_D3D8PSHANDLEOLD"))) { wl_d3d8_guest_pshandle_old(); }
    if (d3d8 && wl_d3d8_guest_ltcgview_old != NULL && (title_flag(cfg, "d3d8ltcgviewold", NULL) || host_switch("WL_XB_D3D8LTCGVIEWOLD"))) { wl_d3d8_guest_ltcgview_old(); }
    if (d3d8 && wl_d3d8_guest_targets16_old != NULL && (title_flag(cfg, "d3d8targets16old", NULL) || host_switch("WL_XB_D3D8TARGETS16OLD"))) { wl_d3d8_guest_targets16_old(); }
    if (d3d8 && wl_d3d8_guest_ltcgmat_old != NULL && (title_flag(cfg, "d3d8ltcgmatold", NULL) || host_switch("WL_XB_D3D8LTCGMATOLD"))) { wl_d3d8_guest_ltcgmat_old(); }
    if (d3d8 && wl_d3d8_guest_stencilclear_old != NULL && (title_flag(cfg, "d3d8stencilclearold", NULL) || host_switch("WL_XB_D3D8STENCILCLEAROLD"))) { wl_d3d8_guest_stencilclear_old(); }
    if (d3d8 && wl_d3d8_guest_plan3_old != NULL && (title_flag(cfg, "d3d8plan3old", NULL) || host_switch("WL_XB_D3D8PLAN3OLD"))) { wl_d3d8_guest_plan3_old(); }
    if (d3d8 && wl_d3d8_guest_texbind_old != NULL && (title_flag(cfg, "d3d8texbindold", NULL) || host_switch("WL_XB_D3D8TEXBINDOLD"))) { wl_d3d8_guest_texbind_old(); }
    if (d3d8 && wl_d3d8_guest_targetreload_old != NULL && (title_flag(cfg, "d3d8targetreloadold", NULL) || host_switch("WL_XB_D3D8TARGETRELOADOLD"))) { wl_d3d8_guest_targetreload_old(); }
    if (title_flag(cfg, "d3d8gxmatold", NULL) || host_switch("WL_XB_D3D8GXMATOLD")) { if (d3d8 && wl_d3d8_guest_gxmat_old != NULL) { wl_d3d8_guest_gxmat_old(); } wl_gx_shadow_set_gxmat_old(true); WL_LOG_I(TAG, "d3d8gxmatold: GX's matrices, projection and display lists made as before"); }
    if (d3d8 && wl_d3d8_guest_skin4_old != NULL && (title_flag(cfg, "d3d8skin4old", NULL) || host_switch("WL_XB_D3D8SKIN4OLD"))) { wl_d3d8_guest_skin4_old(); }
    if (d3d8 && wl_d3d8_guest_tev2_old != NULL && (title_flag(cfg, "d3d8tev2old", NULL) || host_switch("WL_XB_D3D8TEV2OLD"))) { wl_d3d8_guest_tev2_old(); }
    if (d3d8 && wl_d3d8_guest_words2_old != NULL && (title_flag(cfg, "d3d8words2old", NULL) || host_switch("WL_XB_D3D8WORDS2OLD"))) { wl_d3d8_guest_words2_old(); }
    bool real_gpu = !cfg->gpu_stub && wl_xb_gpu_attach_nv2a(texture_arena, texture_bytes) == WL_OK;
    if (!real_gpu) {
        WlXbGpuStub *stub = wl_xb_gpu_stub_create();
        if (stub != NULL) {
            wl_xb_gpu_attach(wl_xb_gpu_stub_ops(), stub);
        }
    }
    WL_LOG_I(TAG, "GPU: %s", real_gpu ? "xbox/gpu's NV2A" : "the idle stub (nothing is drawn)");
    wl_xb_setup_init(cfg->title_dir); // (the set-up every capture, set and stream carries: setup.h)
    if (cfg->manual_lookup != NULL) {
        wl_xb_set_manual_lookup(cfg->manual_lookup);
    }
    WlXbServiceConfig sc;
    wl_xb_service_config_default(&sc);
    if (g_big_stacks) {
        sc.host_stack_bytes = 256u << 10;
    }
    r = wl_xb_service_start(&sc);
    if (r != WL_OK) {
        return r;
    }
    // the play harness (its setting read above)
    {
        if (play != NULL && play[0] != '\0') {
            char out[WL_FS_PATH_MAX];
            if (cfg->play_out == NULL) {
                snprintf(out, sizeof out, "%s/play", cfg->title_dir);
                wl_platform_fs_mkdir(out);
            }
            r = wl_xb_play_start(play, cfg->title_dir, cfg->play_out != NULL ? cfg->play_out : out);
            wl_xb_flightvideo_dir(cfg->play_out != NULL ? cfg->play_out : out); // (the host's; the Wii's are shots/)
            if (r != WL_OK) {
                WL_LOG_E(TAG, "the play harness did not start (%s): %s", play, wl_result_name(r));
            }
        }
    }
    // Direct3D 8 replaced (xbox/d3d8, off by default): the title folder's "d3d8" file or WL_XB_D3D8=1
    if (d3d8) {
        wl_d3d8_guest_enable(&wl_d3d8_binding);
    }
    if (cfg->before_entry != NULL) {
        cfg->before_entry(cfg->user);
    }
    g_boot_us = wl_platform_time_us();
    profile_arm(cfg->title_dir);
    wl_xb_freeze_set_folder(cfg->title_dir); // (the freeze's profile, irq.h)
    // the frame-rate report (fps.h)
    wl_xb_fps_start(wl_xb_gpu_frames(), wl_xb_gpu_flips(), wl_platform_time_us());
    if (WL_XB_LEAN) {
        // the lean build (lean.h): from here warnings and errors only (a crash, a stall, a freeze, a stopped
        // script), and the frame rate's lines
        WL_LOG_I(TAG, "lean: no status lines, no sets; the log takes warnings and errors from the entry point on");
        wl_log_set_level(WL_LOG_LEVEL_WARN);
    }

    // ---- the entry point on a guest thread of its own -------------------------------------------
    WlXbThread *entry = NULL;
    uint32_t stack = xbe->stack_commit != 0 ? xbe->stack_commit : 0x10000u;
    r = wl_xb_thread_create(xbe->entry, 0, 0, stack, WL_XB_PRIORITY_NORMAL, false, &entry);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "cannot start the entry point: %s", wl_result_name(r));
        return r;
    }
    snprintf(entry->name, sizeof entry->name, "entry");
    WL_LOG_I(TAG, "entry point 0x%08x on thread %u (stack 0x%x)", (unsigned)xbe->entry, (unsigned)entry->id,
             (unsigned)stack);
    free(xbe);
    wl_xb_unlock(boot);
    int code = wl_xb_process_wait();
    WL_LOG_I(TAG, "the title left with %d", code);
    runtime_counts_log();
    wl_fpcatch_log(TAG, true); // (the floating-point catcher's counts, when on)
    wl_fpowner_watch_stop();   // (the FP owner rule's tick task off, its counts and records once more)
    wl_fpowner_log(TAG, true);
    wl_mem_census_log(TAG, false); // (the heap's peak over the whole run, and who holds it now)
    wl_platform_heap_log_sites(24);
    // the guest stopped before the platform winds down: its other threads (and the service
    // thread's interrupts and vertical blanks) would go on running the title's code while the
    // card is unmounted and the audio and video are stopped. The service thread first (it may be
    // waiting for the lock), then the lock is the boot thread's for good: no guest code runs again.
    // Each wait is bounded (EXIT_WAIT_MS): a thread that never lets go (a holder parked for good,
    // a service thread stuck in the title's interrupt work) is named in the log and the wind-down
    // goes on without it, so the process ends (a host run once hung here for good after the
    // title's exit line, 1 in 15).
    if (!wl_xb_service_stop_within(EXIT_WAIT_MS)) {
        WL_LOG_W(TAG, "exit: going on without the service thread");
    }
    if (!wl_xb_lock_within(boot, EXIT_WAIT_MS)) {
        WlXbThread *holder = wl_xb_thread_lock_holder();
        WL_LOG_W(TAG, "exit: the guest lock did not come back in %u ms (thread %u, %s, holds it): going on without it",
                 (unsigned)EXIT_WAIT_MS, holder != NULL ? (unsigned)holder->id : 0u, holder != NULL ? holder->name : "-");
        wl_xb_thread_log_guest_stacks();
    }
    wl_xk_files_stop(true); // a guest thread's card transfer outside the guest lock goes no further
    wl_xk_files_flush();    // the files the title left open (its Z: cache slots) whole on the card
#if defined(__wii__)
    wl_platform_log_flush();
#endif
    return code;
}
