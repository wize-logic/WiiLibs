// SPDX-License-Identifier: MIT
// xbox/d3d8's conformance scenes: one set of scenes, each written once as a list of Direct3D 8 calls, made
// for every XDK version the replacement knows (wl_d3d8_xdks) the way a title built with that version's
// headers makes them, and sent through the whole replacement (wl_d3d8_guest_call -> guest/ -> device/ -> GX):
//   - the arguments pushed on a guest stack in guest memory, the first two of a fastcall in ecx and edx, the
//     version's pops checked against its decorated names;
//   - the version's functions (D3D8.h's inlines differ: CreateTexture2, Swap, SetVertexShaderConstant1/4,
//     SetTextureState_Deferred, ...), its render- and texture-stage-state numbers, its simple states' methods;
//   - the resources made by the replacement's Create* in guest memory and filled through Lock as a title fills
//     them; the inline state arrays (D3D__RenderState, D3D__TextureState) and D3D__IndexData at a binding of
//     the scenes' own.
// The host's test (test_d3d8_conformance.c, wl/gxsoft) checks every version's picture byte for byte against
// the others' and each scene's pixel probes; the console's (d3d8conf_console.c, wl_d3d8_conformance.dol)
// draws the same on the real GX and writes its pictures for xbox/d3d8/tools/d3d8conf_compare.py.
//
// Guest memory must be up (wl_xb_mem_init) and GX with it (wl/gxsoft attached on the host).
#ifndef WL_XBOX_D3D8_TESTS_CONFORMANCE_D3D8CONF_H
#define WL_XBOX_D3D8_TESTS_CONFORMANCE_D3D8CONF_H

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "xbox/d3d8/xdk.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { WL_D3C_W = 640, WL_D3C_H = 480 };

// A pixel a scene's picture must hold: rgb within tol in every channel.
typedef struct WlD3cProbe {
    uint16_t x, y;
    uint32_t rgb; // 0xRRGGBB
    uint8_t tol;
    const char *what;
} WlD3cProbe;

typedef struct WlD3cScene {
    const char *name;
    void (*run)(void);
    const WlD3cProbe *probes;
    unsigned probe_count;
} WlD3cScene;

extern const WlD3cScene wl_d3c_scenes[];
extern const unsigned wl_d3c_scene_count;

// The replacement on with xdk's table and a binding of the scenes' own, the device made by the version's
// Direct3D_CreateDevice (640 x 480, X8R8G8B8, D24S8). Guest memory for the stack, the arrays and the
// arguments: 512 KB of it (wl_xb_phys_alloc'd at the first call, kept). WL_OK, or why not (wl_d3c_error).
WlResult wl_d3c_begin(const WlD3d8Xdk *xdk);
// The replacement off again (the device destroyed).
void wl_d3c_end(void);

// Runs scene i (its calls, then Present) and reads its picture back (RGBA8, WL_D3C_W x WL_D3C_H). 0, or -1
// when a call went wrong (a function the version lacks, a wrong pop, the title's own code run, a path the
// replacement logs as not drawn) or no picture came back: wl_d3c_error says what. rgba NULL: drawn again
// only (the console holds a scene on the screen so).
int wl_d3c_run(unsigned i, uint8_t *rgba);
// The scene's probes against a picture: the number that failed (each described into why, the first few).
unsigned wl_d3c_probe(unsigned i, const uint8_t *rgba, char *why, size_t why_bytes);

// What went wrong last ("" when nothing).
const char *wl_d3c_error(void);

// The picture's 32-bit FNV-1a over its RGB bytes (the console's log, the compare's index).
uint32_t wl_d3c_hash(const uint8_t *rgba);

// The files of a picture: <build>_<scene>.bin, a 16-byte header ("D3C1", width, height, the hash, all
// little-endian) and the RGB bytes, rows top first; <build>_<scene>.bmp, 24-bit, bottom-up. bytes: the
// buffer's size; returns the file's size, 0 when it does not fit.
#define WL_D3C_BIN_BYTES (16u + 3u * WL_D3C_W * WL_D3C_H)
#define WL_D3C_BMP_BYTES (54u + 3u * WL_D3C_W * WL_D3C_H)
uint32_t wl_d3c_bin(const uint8_t *rgba, uint8_t *out, uint32_t bytes);
uint32_t wl_d3c_bmp(const uint8_t *rgba, uint8_t *out, uint32_t bytes);

#ifdef __cplusplus
}
#endif

#endif
