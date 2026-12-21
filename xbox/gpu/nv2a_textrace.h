// SPDX-License-Identifier: MIT
// The texture event trace's NV2A side (wl/platform/tex_trace.h): the texture cache's entries, the stages'
// binds and the draws as trace events. Each is called through WL_TEX_TRACE (nothing when the trace is off).
#ifndef WL_XBOX_NV2A_TEXTRACE_H
#define WL_XBOX_NV2A_TEXTRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/platform/tex_trace.h"
#include "xbox/gpu/nv2a_texcache.h"
#include "xbox/gpu/nv2a_texture.h"

#ifdef __cplusplus
extern "C" {
#endif

// an entry's image made (or made again), evicted (`pending`: the GPU may still read it), its memory freed
void wl_nv2a_textrace_made(const WlNv2aTexEntry *e);
void wl_nv2a_textrace_evict(const WlNv2aTexEntry *e, bool pending);
void wl_nv2a_textrace_free(const void *image);
// a texture put off or refused (WL_TEX_TRACE_PUT_OFF, WL_TEX_TRACE_REFUSED)
void wl_nv2a_textrace_texture(WlTexTraceKind kind, const WlNv2aTexture *t, size_t bytes);
// a stage's stand-in image written
void wl_nv2a_textrace_standin(unsigned stage, const WlNv2aTexture *t, const void *image, size_t bytes, uint32_t rgba);
// Stage `stage`'s texture `t` bound as `e` (NULL: not bound: hidden, or the picture drawn) given to GX as `desc`
// (NULL with e), `causes` the textures-seen bits; with the option WL_TEX_TRACE_VERIFY, an image made by the
// cache hashed again at its first bind of a frame (WL_TEX_TRACE_CHANGED when its bytes changed).
void wl_nv2a_textrace_bind(unsigned stage, const WlNv2aTexture *t, const WlNv2aTexEntry *e, uint32_t causes,
                           const WlGxTexDesc *desc);
// a draw after its binds: `flags` 1 hidden, 2 approximated; `layout` texcoords | colours << 8 | channels << 12
void wl_nv2a_textrace_draw(uint8_t flags, uint32_t layout, const WlNv2aTexEntry *const *entries, unsigned stages);

#ifdef __cplusplus
}
#endif

#endif
