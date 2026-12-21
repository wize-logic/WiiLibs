#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The replacement path (xbox/d3d8) and the translation path (xbox/gpu) kept apart, checked on the built libraries.

    check_separation.py --nm NM --converters LIB --model-gx LIB --replacement LIB... --runtime LIB...

Rules, from each archive's symbols (nm):
  1. The replacement's libraries use nothing of the translation path's NV2A model: of wl_xbox they may reference
     only what its converters define (psh*.o, vsh.o, xbox_tex.o: register combiners to TEV, vertex programs,
     the Xbox's texture formats), and nothing wl_xbox_gx (the NV2A's draws on GX) defines.
  2. The translation path does not depend on the replacement: wl_xbox and wl_xbox_gx reference no symbol the
     replacement's libraries define.
  3. The runtime reaches the replacement only through the boot hook, weakly (a title without the replacement
     links): the symbols in ALLOWED_RUNTIME, each an undefined weak reference.
Exit 0 when all hold, 1 naming every reference that breaks one, 2 when a library cannot be read.
"""
import argparse
import subprocess
import sys

# the converters' objects in wl_xbox (xbox/gpu/CMakeLists.txt); every other member of it is the NV2A model
CONVERTERS = ("psh.c.o", "psh_bias.c.o", "psh_cache.c.o", "vsh.c.o", "xbox_tex.c.o",
              "psh.c.obj", "psh_bias.c.obj", "psh_cache.c.obj", "vsh.c.obj", "xbox_tex.c.obj")
# what xbox/runtime/boot.c may reference of the replacement (guest.h), always weakly
ALLOWED_RUNTIME = {"wl_d3d8_binding", "wl_d3d8_guest_enable", "wl_d3d8_guest_prepare", "wl_d3d8_guest_retire_old",
                   "wl_d3d8_guest_same_address", "wl_d3d8_guest_vblank_old",
                   "wl_d3d8_guest_fetch_old", "wl_d3d8_guest_state_old", "wl_d3d8_guest_state2_old", "wl_d3d8_guest_vsh_old",
                   "wl_d3d8_guest_batch_old", "wl_d3d8_guest_draw_old", "wl_d3d8_guest_vsh2_old",
                   "wl_d3d8_guest_vbcache", "wl_d3d8_guest_vertex_arena", "wl_d3d8_guest_skin_old",
                   "wl_d3d8_guest_overlap_old",
                   "wl_d3d8_guest_combine2_old",
                   "wl_d3d8_guest_drawself_old",
                   "wl_d3d8_guest_vsh3_old",
                   "wl_d3d8_guest_sync_old",
                   "wl_d3d8_guest_skintex_old",
                   "wl_d3d8_guest_psh3_old",
                   "wl_d3d8_guest_light_old",
                   "wl_d3d8_guest_glue2_old",
                   "wl_d3d8_guest_fetchcache",
                   "wl_d3d8_guest_ffpath_old",
                   "wl_d3d8_guest_plan_old",
                   "wl_d3d8_guest_texmem_old",
                   "wl_d3d8_guest_approxenv_old",
                   "wl_d3d8_guest_approxskin_old",
                   "wl_d3d8_guest_spheremap_old",
                   "wl_d3d8_guest_particles_old",
                   "wl_d3d8_guest_skinkeys_old",
                   "wl_d3d8_guest_skinrest_old",
                   "wl_d3d8_guest_litplan_old",
                   "wl_d3d8_guest_drawoh2_old",
                   "wl_d3d8_guest_vbmem_old",
                   "wl_d3d8_guest_rigidskin_old",
                   "wl_d3d8_guest_skinarrays_old",
                   "wl_d3d8_guest_combine3_old",
                   "wl_d3d8_guest_fetch3_old",
                   "wl_d3d8_guest_planmemo_old",
                   "wl_d3d8_guest_glue3_old",
                   "wl_d3d8_guest_dlist_old",
                   "wl_d3d8_guest_psq_old",
                   "wl_d3d8_guest_vtx2_old",
                   "wl_d3d8_guest_fetchexp_old",
                   "wl_d3d8_guest_slice_old",
                   "wl_d3d8_guest_drawoh3_old",
                   "wl_d3d8_guest_watchask_old",
                   "wl_d3d8_guest_ffcolor_old",
                   "wl_d3d8_guest_evictroom_old",
                   "wl_d3d8_guest_pv3_old",
                   "wl_d3d8_guest_modes_old",
                   "wl_d3d8_guest_push_old",
                   "wl_d3d8_guest_sb_old",
                   "wl_d3d8_guest_stencil2_old",
                   "wl_d3d8_guest_sb_lights_old",
                   "wl_d3d8_guest_vbroom_old",
                   "wl_d3d8_guest_modes_old",
                   "wl_d3d8_guest_stencilcount_old",
                   "wl_d3d8_guest_modes_old",
                   "wl_d3d8_guest_event_hook",
                   "wl_d3d8_guest_modes_old",
                   "wl_d3d8_guest_watchask_old",
                   "wl_d3d8_guest_nulltex_old",
                   "wl_d3d8_guest_parkwhole_old",
                   "wl_d3d8_guest_efbtarget_old",
                   "wl_d3d8_guest_destroy_old",
                   "wl_d3d8_guest_rtview_old",
                   "wl_d3d8_guest_glue4_old",
                   "wl_d3d8_guest_pb_old",
                   "wl_d3d8_guest_ltcgsync_old",
                   "wl_d3d8_guest_stencilcount2_old",
                   "wl_d3d8_guest_sphere2_old",
                   "wl_d3d8_guest_skin3_old",
                   "wl_d3d8_guest_draw4_old",
                   "wl_d3d8_guest_copyrects_old",
                   "wl_d3d8_guest_pshandle_old",
                   "wl_d3d8_guest_ltcgview_old",
                   "wl_d3d8_guest_targets16_old",
                   "wl_d3d8_guest_ltcgmat_old",
                   "wl_d3d8_guest_stencilclear_old",
                   "wl_d3d8_guest_plan3_old",
                   "wl_d3d8_guest_texbind_old",
                   "wl_d3d8_guest_targetreload_old",
                   "wl_d3d8_guest_gxmat_old",
                   "wl_d3d8_guest_skin4_old",
                   "wl_d3d8_guest_tev2_old",
                   "wl_d3d8_guest_words2_old"}


def symbols(nm, lib):
    """{member: (defined set, undefined set, weak-undefined set)} of an archive"""
    try:
        out = subprocess.run([nm, "-A", lib], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        print(f"check_separation: cannot read {lib}: {e}", file=sys.stderr)
        sys.exit(2)
    members = {}
    prefix = lib + ":"
    for line in out.splitlines():
        # "<lib>:<member>:<value or blanks> <kind> <name>"
        if not line.startswith(prefix):
            continue
        member, _, rest = line[len(prefix):].partition(":")
        parts = rest.split()
        if len(parts) < 2:
            continue
        kind, name = parts[-2], parts[-1]
        d, u, w = members.setdefault(member, (set(), set(), set()))
        if kind == "U":
            u.add(name)
        elif kind in ("w", "v"):        # a weak reference, undefined here
            w.add(name)
        elif kind.isupper():            # a global definition (T, D, B, R, C, W, V, ...); locals are left out
            d.add(name)
    return members


def defined(members, keep=lambda m: True):
    return set().union(*[d for m, (d, _, _) in members.items() if keep(m)]) if members else set()


def referenced(members):
    return set().union(*[u | w for _, (_, u, w) in members.items()]) if members else set()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--nm", default="nm")
    ap.add_argument("--converters", required=True, help="wl_xbox (the converters and the NV2A model)")
    ap.add_argument("--model-gx", required=True, help="wl_xbox_gx (the NV2A's draws on GX)")
    ap.add_argument("--replacement", nargs="+", required=True, help="wl_xbox_d3d8, wl_xbox_d3d8_guest, wl_xbox_d3d8_xdk")
    ap.add_argument("--runtime", nargs="+", required=True, help="wl_xboxrt and wl_xboxrt_boot")
    a = ap.parse_args(argv)

    xbox = symbols(a.nm, a.converters)
    gx = symbols(a.nm, a.model_gx)
    model = defined(xbox, lambda m: m not in CONVERTERS) | defined(gx)
    converters = defined(xbox, lambda m: m in CONVERTERS)
    rep = {lib: symbols(a.nm, lib) for lib in a.replacement}
    rep_defined = set().union(*[defined(m) for m in rep.values()])
    bad = []

    for lib, members in rep.items():
        for member, (_, u, w) in sorted(members.items()):
            for name in sorted((u | w) & model):
                bad.append(f"1: {lib}({member}) uses the NV2A model's {name}")
    used_converters = set().union(*[referenced(m) for m in rep.values()]) & converters

    for lib, members in ((a.converters, xbox), (a.model_gx, gx)):
        for member, (_, u, w) in sorted(members.items()):
            for name in sorted((u | w) & rep_defined):
                bad.append(f"2: the translation path's {lib}({member}) uses the replacement's {name}")

    for lib in a.runtime:
        for member, (_, u, w) in sorted(symbols(a.nm, lib).items()):
            for name in sorted(u & rep_defined):
                bad.append(f"3: {lib}({member}) references the replacement's {name} strongly")
            for name in sorted((w & rep_defined) - ALLOWED_RUNTIME):
                bad.append(f"3: {lib}({member}) references the replacement's {name} (not the boot hook)")

    for line in bad:
        print(line)
    print(f"check_separation: {len(bad)} references across the paths; the replacement uses "
          f"{len(used_converters)} of the converters' {len(converters)} symbols and none of the model's {len(model)}"
          if not bad else f"check_separation: {len(bad)} references across the paths")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
