// SPDX-License-Identifier: MIT
// The Xbox's devices for a title that has to get through its XDK libraries' initialisation without
// sound or network yet: each answers as idle or absent hardware would, so the init loops end (and
// DirectSoundCreate and XNetStartup fail the way a title tolerates); the USB controllers and the
// gamepads behind them are modelled (usb.h). And the GPU's place: the NV2A device and its vertical
// blank interrupt, wired to a model through WlXbGpuOps (xbox/gpu's NV2A, or the idle stub here).
//
// Register numbers are from public descriptions of the hardware: the OHCI 1.0a specification
// (USB), Intel's AC'97 2.3 bus-master interface (the MCPX ACI follows it), envytools' NV register
// database (nv_mmio, nv03-nv50 PMC/PBUS/PFIFO/PTIMER/PFB/PGRAPH/PCRTC) for the NV2A.
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_XB_NV2A_BASE 0xFD000000u
#define WL_XB_NV2A_SIZE 0x01000000u
#define WL_XB_APU_BASE 0xFE800000u
#define WL_XB_APU_SIZE 0x00080000u
#define WL_XB_AC97_BASE 0xFEC00000u
#define WL_XB_AC97_SIZE 0x00001000u
#define WL_XB_USB0_BASE 0xFED00000u
#define WL_XB_USB1_BASE 0xFED08000u
#define WL_XB_USB_SIZE 0x00001000u
#define WL_XB_NIC_BASE 0xFEF00000u
#define WL_XB_NIC_SIZE 0x00000400u
#define WL_XB_FLASH_BASE 0xFF000000u
#define WL_XB_FLASH_SIZE 0x01000000u

// Registers the MCPX's devices: APU (registers kept, its sample counter running), AC'97 (no
// codec ready: DirectSoundCreate gives up; the bus master's reset bits clear themselves), the two
// OHCI controllers with the gamepads (usb.h, with `usb`'s settings; NULL: the defaults), the NIC
// (registers kept, nothing happens) and the flash (reads zero). The idle ones log the first touch
// of a register they do not model, once.
struct WlXbUsbConfig;
WlResult wl_xb_devices_register_mcpx(void);
WlResult wl_xb_devices_register_mcpx_usb(const struct WlXbUsbConfig *usb);

// ---- The audio hardware ------------------------------------------------------------------------

// xbox/apu's APU and AC'97 models in place of the idle ones (audio.c, built when xbox/apu is):
// the devices at 0xFE800000 and 0xFEC00000, their interrupt lines (5 and 6), a service tick that
// runs the APU's frames and moves the AC'97's bus masters, and the output: the platform's audio
// at 48 kHz (the Wii), a WAV file (the host). The host reads its settings from the environment:
// WL_XB_AUDIO_WAV=<file> writes everything played, WL_XB_AUDIO_TRACE=<file> logs every APU and
// AC'97 access with the translated function that made it, WL_XB_AUDIO_HASH=<file> writes running
// checksums of the APU's mixbins and output once a second of audio (two runs of the deterministic
// mode compare line by line), WL_XB_AUDIO=0 keeps the idle devices.
typedef struct {
    uint32_t tick_us;         // how often the frames run: 4000 (6 frames)
    uint32_t latency_frames;  // frames queued ahead of the platform output: 48 (32 ms)
    bool output;              // start the platform's audio output (true)
    bool off;                 // keep the idle devices: DirectSoundCreate fails, the title is silent
    const char *wav_path;     // the host: a WAV of the output (NULL: none)
    const char *trace_path;   // the host: the MMIO trace (NULL: none)
    const char *hash_path;    // the host: the mixbin and output checksums (NULL: none)
    // the APU model's first, plainer code paths (WlXboxApuConfig.plain: the same output, slower;
    // the file "apuplain" in the title folder, WL_XB_APU_PLAIN=1 on the host)
    bool apu_plain;
    // the APU model's code paths before its fast paths (WlXboxApuConfig.old: the same output; the
    // file "apuold" in the title folder, WL_XB_APU_OLD=1 on the host)
    bool apu_old;
    // the platform output's WL_AUDIO_OLD_* bits (wl_platform_audio_old): its SDK rules switched off
    // one by one (files in the title folder, WL_XB_<NAME>=1 on the host: wl_xb_audio_old_switches)
    uint32_t platform_old;
    // the APU model's code paths before its second fast paths (WlXboxApuConfig.old2: the same
    // output; the file "apu2old" in the title folder, WL_XB_APU2_OLD=1 on the host)
    bool apu2_old;
    // the APU model's frames made one at a time, as before its batched frames (.old3: the same
    // output; the file "apu3old" in the title folder, WL_XB_APU3_OLD=1 on the host)
    bool apu3_old;
    // the APU model's exact mix (WlXboxApuConfig.exact: without it, its 22 kHz voices are mixed at
    // half the rate in its frames made at once; the file "apuexact" in the title folder,
    // WL_XB_APU_EXACT=1 on the host)
    bool apu_exact;
    // the APU model's frames at once as before d3d8/fps-apuapprox2 (WlXboxApuConfig.approx2_old:
    // the same output; the file "apuapprox2old" in the title folder, WL_XB_APU_APPROX2_OLD=1 on
    // the host)
    bool apu_approx2_old;
    // the APU model's frames at once as before d3d8/fps-apuapprox3 (WlXboxApuConfig.approx3_old:
    // with apuexact the same output; the file "apuapprox3old" in the title folder,
    // WL_XB_APU_APPROX3_OLD=1 on the host)
    bool apu_approx3_old;
    // the APU model's frames at once as before d3d8/fps-apu4 (WlXboxApuConfig.apu4_old: quiet voices
    // and those at 12 kHz or below at their own rates; the file "apu4old" in the title folder,
    // WL_XB_APU4OLD=1 on the host)
    bool apu4_old;
} WlXbAudioConfig;
void wl_xb_audio_config_default(WlXbAudioConfig *cfg);
// The WL_AUDIO_OLD_* bits the title folder's files ask for: "audiostopold" (no fade before the
// output stops), "audiomonoold" (stereo on a console set to mono), "aidmawatchold" (AESND's AI DMA
// interrupts not timed). Logs each one found.
uint32_t wl_xb_audio_old_switches(const char *title_dir);
// Call after wl_xb_devices_register_mcpx. WL_ERR_UNSUPPORTED in a build without xbox/apu.
WlResult wl_xb_audio_attach(const WlXbAudioConfig *cfg);
// One line: frames run, voices a frame, the time a frame costs, notifiers, traps, underruns (also
// logged every 10 s while the title runs).
void wl_xb_audio_log_status(void);

// ---- The GPU -----------------------------------------------------------------------------------

// A GPU model behind 0xFD000000 (offsets from it), its vertical blank, and its interrupt line.
typedef struct {
    uint32_t (*mmio_read)(void *gpu, uint32_t offset, unsigned size);
    void (*mmio_write)(void *gpu, uint32_t offset, uint32_t value, unsigned size);
    void (*vblank)(void *gpu);             // at each host vertical blank (lock held)
    bool (*irq_pending)(const void *gpu);  // the GPU's interrupt line (WL_XB_IRQ_GPU)
} WlXbGpuOps;

// Registers the device at 0xFD000000, the service's vblank hook and the level source of line 3.
WlResult wl_xb_gpu_attach(const WlXbGpuOps *ops, void *gpu);

// The idle stub: no drawing. A PUT write is consumed at once (GET = PUT on the channel, and on
// PFIFO's CACHE1 mirror), PFB's write-back flush bit clears itself, the FIFO and graph report idle
// and empty, PTIMER runs in nanoseconds, the framebuffer is 64 MB, interrupt status registers are
// write-one-to-clear, and each vblank sets PCRTC's interrupt (line 3 asserted while PCRTC and PMC
// enable it). Every other register keeps what was written.
typedef struct WlXbGpuStub WlXbGpuStub;
WlXbGpuStub *wl_xb_gpu_stub_create(void);
const WlXbGpuOps *wl_xb_gpu_stub_ops(void);
typedef struct {
    uint32_t puts;          // DMA_PUT writes
    uint32_t last_put;
    uint32_t flips;         // PCRTC_START writes
    uint32_t last_start;
    uint32_t vblanks;
    uint32_t irq_acks;      // PCRTC interrupt cleared by the guest
} WlXbGpuStubStats;
void wl_xb_gpu_stub_stats(const WlXbGpuStub *gpu, WlXbGpuStubStats *out);

// xbox/gpu's NV2A model behind the same interface (nv2a_adapter.c, built when xbox/gpu has it):
// creates the model with phys_ptr = the guest's window and attaches it, its converted textures
// kept in `texture_arena` (`texture_bytes`, 32-byte aligned; NULL: the heap, within
// `texture_bytes` or 8 MB) and checked through the write watch (mem.h). WL_ERR_UNSUPPORTED in a
// build without it.
WlResult wl_xb_gpu_attach_nv2a(void *texture_arena, uint32_t texture_bytes);
// The GX backend wl_xb_gpu_attach_nv2a made (xbox/gpu/nv2a_gx.h), which the capture bench (bench.h)
// replays through: NULL before, when GX did not start, or without xbox/gpu's model (not defined).
struct WlNv2aGx;
struct WlNv2aGx *wl_xb_gpu_nv2a_gx(void);
// Captures `frames` frames of the GPU's work (push buffers and the guest memory they read;
// xbox/gpu/nv2a_capture.h) into `path`, starting `after_vblanks` vertical blanks from now, for
// xbox/tools/xbox_nv2a_replay. On the host the WL_XB_CAPTURE environment variable sets it too:
// "path[,frames[,after vblanks]]". Nothing when xbox/gpu's NV2A model is not built in.
void wl_xb_gpu_capture(const char *path, uint32_t frames, uint32_t after_vblanks);
// A hook on the capture wl_xb_gpu_capture just armed (given after it: each wl_xb_gpu_capture clears it):
// fn(user, 0, flip) when it begins, fn(user, n, flip) at the flip that ends its n-th frame
// (wl_nv2a_capture_on_frame), from inside the GPU's flip. Nothing without xbox/gpu's model.
void wl_xb_gpu_capture_on_frame(void (*fn)(void *user, uint32_t frame, uint32_t flip), void *user);
// The flips the GPU has shown (PCRTC_START writes), 0 without xbox/gpu's model: the freeze watch's
// sign of life.
uint32_t wl_xb_gpu_flips(void);
// The frames the title finished (FLIP_INCREMENT_WRITEs: one a picture; Halo flips twice a frame), 0 without
// xbox/gpu's model: the frame-rate report's rate (fps.h).
uint32_t wl_xb_gpu_frames(void);
// A replacement of the title's Direct3D (xbox/d3d8) counts each present here: one frame and one flip of the two above.
void wl_xb_gpu_count_present(void);
// A capture is armed or still being written (the play harness's quit waits for it).
bool wl_xb_gpu_capture_busy(void);
// The vertex programs the GPU decodes that the title does not have compiled ahead of time are
// appended to the file `path` (the boot code's: <hard disk folder>/vsh_programs.inc), as
// xbox/tools/xbox_vsh_codegen.c takes them, each once: the title's build compiles the list into C
// (wl_add_xbox_title, the title config's "vertex_programs"), which the runtime then runs in place
// of the interpreter. NULL or "": no list. Call it before wl_xb_gpu_attach_nv2a. Nothing when
// xbox/gpu's NV2A model is not built in.
void wl_xb_gpu_set_program_list(const char *path);
// A vertex program (`count` instructions of four words, the NV2A's) the GPU interface or the Direct3D 8 replacement's
// device (xbox/d3d8/device/program.c, which finds this weakly) compiled: `native` when the title has it compiled ahead
// of time. One that is not, and is not in the list, is appended to it (the same file, format and hash for both routes).
void wl_xb_vsh_program_seen(const uint32_t *words, unsigned long count, bool native);
// Whether the GX backend may leave a draw's vertices to GX's transform unit (xbox/gpu/nv2a_gx.h's
// no_xf; on by default): off, every vertex goes through the program on the processor, to the bit.
// The boot code turns it off for a file "noxf" in the title's folder (and WL_XB_NO_XF on the host).
// Call it before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_set_transform_unit(bool on);
// Whether a colour that is a light's dot product may be lit by GX's transform unit (nv2a_gx.h's
// no_xf_light; on by default): off, the processor makes it and the rest of the draw stays on the
// unit. The boot code turns it off for a file "noxflight" (and WL_XB_NO_XF_LIGHT on the host).
void wl_xb_gpu_set_transform_unit_light(bool on);
// Whether a skinned model's d0 may be lit by GX's transform unit from the normal its program's lit
// fused form sends (nv2a_gx.h's no_xf_skin; on by default): off, the processor makes it. The boot
// code turns it off for a file "noxfskin" (and WL_XB_NO_XF_SKIN on the host).
void wl_xb_gpu_set_transform_unit_skin(bool on);
// Whether a draw whose position is GX's transform unit's may have its other outputs made by the
// program's fused form for it ("x", nv2a_gx.h's no_fused_xf; on by default): off, the general way
// (fetched, run, packed). The boot code turns it off for a file "nofusedxf" (WL_XB_NO_FUSED_XF on the host).
void wl_xb_gpu_set_fused_xf(bool on);
// Whether the processor goes on with the next frame while GX draws this one (xbox/gpu/nv2a_gx.h's
// overlap; on by default): off, each frame's end waits for GX to finish it. The boot code turns it off
// for a file "nooverlap" in the title's folder (and WL_XB_NOOVERLAP on the host). Call it
// before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_set_frame_overlap(bool on);
// Occlusion queries counted by their area alone, as before their depth test (before the GPU attaches).
void wl_xb_gpu_set_query_by_area(bool on);
// The render targets and the back buffer's park always of the heap (on: as before 2026-10-18), not a
// free piece of the textures' arena first (xbox/gpu/nv2a_gx.h's targets_on_heap). The boot code turns
// it on for a file "heaptargets" in the title's folder. Before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_set_targets_on_heap(bool on);
// The GX backend's vertex arrays kept for GX to read by index (xbox/gpu/nv2a_vcache.h: a level's
// static geometry converted once, its draws through the transform unit sending indices alone), in
// `arena` (`bytes`, 32-byte aligned; NULL: the end of the textures' arena when that leaves them 8 MB,
// else the heap, within `bytes`), checked through the write watch. 0 bytes: none (the default). The
// boot code sets it for a file "vcache" in the title's folder (its text the KB, 1024 when empty;
// WL_XB_VCACHE_KB on the host). Call it before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_set_vertex_cache(void *arena, uint32_t bytes);
// The vertex path's dcbt ahead of the guest's vertex data and push buffer (xbox/gpu/nv2a_kelvin.h's
// wl_nv2a_set_prefetch; on by default, PowerPC only). The boot code turns it off for a file
// "noprefetch" in the title's folder, for an A/B on the console.
void wl_xb_gpu_set_prefetch(bool on);
// The pusher's header loop as it was before the method table's run kinds (xbox/gpu/nv2a_kelvin.h's
// wl_nv2a_set_old_push): a file "oldpush" in the title's folder (or WL_XB_OLDPUSH on the host), for
// an A/B on the console.
void wl_xb_gpu_set_old_push(bool on);
// The guest lock kept through GX's waits (a file "holdgxlock" in the title's folder, WL_XB_HOLD_GX_LOCK
// on the host), as before 2026-10-18: by default a wait gives it up to the other threads once its work
// is done (nv2a_adapter.c, thread.h's wl_xb_gpu_wait_begin). Call it before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_set_hold_gx_lock(bool on);
// xbox/gpu's model as the NV2A's registers and interrupts alone, with no GX backend (no textures' arena, no
// records, nothing drawn): Direct3D 8 replaced (xbox/d3d8) draws itself, in the arena the boot gives it instead.
// Call it before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_set_registers_only(bool on);
// The guest bytes of new textures a frame converts at its draws before the rest are put off (made
// while the processor waits for GX at the frame's end, or in a later frame; xbox/gpu/nv2a_texcache.h's
// frame_budget): WL_XB_TEXTURE_FRAME_BUDGET by default, 0 for none. The boot code sets 0 for a file
// "lazytex" in the title's folder (and WL_XB_LAZYTEX on the host). Call it before wl_xb_gpu_attach_nv2a.
enum { WL_XB_TEXTURE_FRAME_BUDGET = 1024 * 1024 };
void wl_xb_gpu_set_texture_budget(uint32_t bytes);
// The texture cache's switches read from the title's folder (and their WL_XB_* twins on the host):
// "texbudgetold", "texwaitold", "texarenaold" and "heapfill" (nv2a_texcache.h, xbox/README.md's switch
// table). Call it before wl_xb_gpu_attach_nv2a.
void wl_xb_gpu_texture_options(const char *title_dir);

#ifdef __cplusplus
}
#endif
