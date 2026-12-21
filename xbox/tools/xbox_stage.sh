#!/bin/bash
# xbox_stage.sh: an Xbox game, from its disc image (.iso) or its executable (.xbe), recompiled for the Wii and staged
# as a folder whose contents go onto the SD card's root:
#   apps/<name>/boot.dol, meta.xml   the Homebrew Channel's entry (and boot.mem2: a big title's code linked into MEM2,
#                                    also in the title folder; xbox/tools/xbox_mem2_code.py)
#   xbox/<name>/                     the title folder: the disc's files (the guest's D:), hdd/ (its C:, E: and cache
#                                    drives), logs/, and the switch files ("d3d8": the Direct3D 8 replacement on)
#
#   xbox_stage.sh <game.iso | game.xbe> [--name NAME] [--out DIR] [--work DIR] [--translation] [--clean] [-j N]
#                 [--sigs DIR] [--wiilibs DIR]
#
# The route: the Direct3D 8 replacement (xbox/d3d8) by default. The title's D3D8 library functions are found by
# xbox/d3d8/tools/xdk_d3d8.py's match against the XDK signature database (--sigs, $WL_D3D8_SIGS; kept outside the
# repository), bound into the build, and the title folder gets the "d3d8" file that turns the replacement on.
# A title that links D3D8LTCG (Direct3D built with link-time code generation, compiled into the game itself) is bound by
# the match's LTCG mode (fingerprints, the functions' own conventions); <work>/d3d8_ltcg.json, when there, gives it the
# title's overrides (xdk_d3d8.py's --ltcg: what the fingerprints miss, the argument maps; the title's, never committed).
# --translation (EXPERIMENTAL, off by default): no binding; the NV2A push buffers are translated to GX (xbox/gpu).
#
# --name   the title's name: its folders on the card and the DOL's (default: the input's file name, or the folder's
#          for a default.xbe; lowercase letters, digits and _)
# --out    the staging folder (default: <the input's folder>/<name>_sd); a disc already unpacked there is kept
# --work   the title project made for the build (default ~/xbox-titles/<name>: CMakeLists.txt, <name>.json, d3d8/,
#          default.xbe) and its Wii build tree (build-wii/, removed at the end with --clean)
# -j       the build's jobs (default: every core)
# Paths may be given as Windows paths (C:\...): xbox_stage.bat passes them as they are.
#
# What one title was tuned and checked with stays that title's: a new title is built without the recompiler's keys that
# rest on what Halo was shown to do (x87_relaxed, x87_pc53, icall_abi, manual_abi, stack_icall: on in <work>/<name>.json
# once checked), and runs without the approximations approved for Halo (the title folder's "approx" file tries them).
# What is made from the game (the unpacked disc, the generated code, the DOL) never goes into the repository.
# Needs: devkitPPC ($DEVKITPRO, default /opt/devkitpro), cmake, ninja, a python3 with capstone (pip install capstone).
# The recompiler keeps its stages in a cache (~/.cache/wiilibs/xbox_recomp, 4 GB at most): WL_XBOX_RECOMP_CACHE=off
# turns it off, another folder moves it.
set -euo pipefail

die() { echo "xbox_stage: $*" >&2; exit 1; }
say() { echo "xbox_stage: $*"; }
winpath() { # a Windows path (C:\..., \\server\...) as WSL sees it; anything else as it is
    case "$1" in
        [A-Za-z]:\\*|[A-Za-z]:/*|\\\\*) wslpath -a "$1" ;;
        *) printf '%s\n' "$1" ;;
    esac
}

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WL=$(cd "$HERE/../.." && pwd)
IN="" NAME="" OUT="" WORK="" ROUTE=d3d8 CLEAN=0 JOBS=$(nproc)
SIGS=${WL_D3D8_SIGS:-}
while [ $# -gt 0 ]; do
    case "$1" in
        --name) NAME=$2; shift 2 ;;
        --out) OUT=$(winpath "$2"); shift 2 ;;
        --work) WORK=$(winpath "$2"); shift 2 ;;
        --translation) ROUTE=translation; shift ;;
        --clean) CLEAN=1; shift ;;
        -j) JOBS=$2; shift 2 ;;
        --sigs) SIGS=$(winpath "$2"); shift 2 ;;
        --wiilibs) WL=$(winpath "$2"); shift 2 ;;
        -h|--help) sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) die "unknown option $1 (--help lists them)" ;;
        *) [ -z "$IN" ] || die "one game at a time ($IN, $1)"; IN=$(winpath "$1"); shift ;;
    esac
done
[ -n "$IN" ] || die "usage: xbox_stage.sh <game.iso | game.xbe> [options] (--help)"
[ -f "$IN" ] || die "no such file: $IN"
IN=$(readlink -f "$IN")
case "${IN,,}" in
    *.iso) KIND=iso ;;
    *.xbe) KIND=xbe ;;
    *) die "$IN: not an .iso or an .xbe" ;;
esac
if [ -z "$NAME" ]; then
    NAME=$(basename "$IN"); NAME=${NAME%.*}
    [ "${NAME,,}" = default ] && NAME=$(basename "$(dirname "$IN")")
fi
NAME=$(printf '%s' "$NAME" | tr '[:upper:]' '[:lower:]' | tr -c 'a-z0-9_' '_' | sed 's/^_*//; s/_*$//')
[ -n "$NAME" ] || die "no usable name: give --name"
OUT=${OUT:-$(dirname "$IN")/${NAME}_sd}
WORK=${WORK:-$HOME/xbox-titles/$NAME}
T=$OUT/xbox/$NAME
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro} DEVKITPPC=${DEVKITPPC:-${DEVKITPRO:-/opt/devkitpro}/devkitPPC}
# (run from Windows, xbox_stage.bat's shell is a login shell that is not interactive: a ~/.bashrc that returns early
# for those leaves Homebrew's and the user's tool folders off the PATH; they go first, as in an interactive shell)
for d in "$HOME/.local/bin" /home/linuxbrew/.linuxbrew/bin "$HOME/.linuxbrew/bin"; do
    [ -d "$d" ] && case ":$PATH:" in *":$d:"*) ;; *) PATH="$d:$PATH" ;; esac
done
export PATH

# ---- what the build needs, checked before anything is written
[ -f "$WL/xbox/cmake/XboxTitle.cmake" ] || die "$WL is not a WiiLibs checkout (--wiilibs)"
[ -f "$DEVKITPRO/cmake/Wii.cmake" ] || die "no devkitPPC at $DEVKITPRO (set DEVKITPRO)"
command -v cmake > /dev/null || die "no cmake"
NINJA=$(command -v ninja) || die "no ninja"
python3 -c "import capstone" 2> /dev/null || die "python3 has no capstone (pip install capstone)"
if [ $ROUTE = d3d8 ]; then
    [ -d "$SIGS" ] || die "no D3D8 signature database at $SIGS (--sigs, WL_D3D8_SIGS; made by xdk_d3d8.py sigs from the XDKs); --translation builds without the replacement (experimental)"
fi
say "$NAME: $KIND $IN"
say "  route: $([ $ROUTE = d3d8 ] && echo 'the Direct3D 8 replacement' || echo 'the translation (experimental)')"
say "  staging: $OUT"
say "  title project and build: $WORK"
mkdir -p "$T" "$WORK"

# ---- 1. the title folder: the disc's files (or the XBE's folder), default.xbe at its top
if [ $KIND = iso ]; then
    stamp="$(stat -c '%s %Y' "$IN") $IN"
    if [ -f "$T/default.xbe" ] && [ "$(cat "$T/.wl_unpacked" 2> /dev/null)" = "$stamp" ]; then
        say "1/4 the disc is already unpacked in $T"
    else
        say "1/4 unpacking the disc into $T (a few minutes)"
        (cd "$WL/xbox/recomp" && python3 -m tools.xiso unpack "$IN" -o "$T") > "$WORK/unpack.log" 2>&1 \
            || { tail -n 5 "$WORK/unpack.log" >&2; die "the disc did not unpack (log: $WORK/unpack.log)"; }
        [ -f "$T/default.xbe" ] || die "the disc has no default.xbe at its root"
        printf '%s\n' "$stamp" > "$T/.wl_unpacked"
        say "    $(tail -n 1 "$WORK/unpack.log")"
    fi
else
    src=$(dirname "$IN")
    if [ "$(readlink -f "$src")" != "$(readlink -f "$T")" ]; then
        say "1/4 copying the game's folder $src into $T"
        cp -r "$src/." "$T/"
    fi
    [ "$(basename "$IN")" = default.xbe ] || cp "$IN" "$T/default.xbe"
fi
mkdir -p "$T/hdd/C" "$T/hdd/E" "$T/hdd/X" "$T/hdd/Y" "$T/hdd/Z" "$T/logs"
cp "$T/default.xbe" "$WORK/default.xbe"

# ---- 2. the title project: the binding (the replacement's route) and the build files
# (what is checked for one title only stays off for a new one: the recompiler's keys whose exactness rests on what Halo
# was shown to do: x87_relaxed and x87_pc53 (the title runs at 53-bit precision, never selects 24), icall_abi (an
# indirect call's target keeps the calling convention; -DRECOMP_ICALL_ABI_CHECK tests it), manual_abi and stack_icall
# (an indirect call's callee cleans every push before it: a register saved first, as JSRF's push esi before a method's
# three arguments, is taken for one, and the slots read after the call are named 4 bytes off); set them true in
# <work>/<name>.json once checked for this title. The runtime's approximations are off unless the title opts in:
# the title folder's "approx" file tries them, boot.h's WlXbTitleConfig.approximations)
OFF_KEYS='"x87_relaxed": false, "x87_pc53": false, "icall_abi": false, "manual_abi": false, "stack_icall": false'
cfg='{"name": "'$NAME'", '$OFF_KEYS'}'
rm -rf "$WORK/d3d8"
if [ $ROUTE = d3d8 ]; then
    # (the XBE's library version table: D3D8 is the library the replacement's signatures are made from; D3D8LTCG, its
    # link-time code generation build, is compiled into each title anew: the match's LTCG mode places it)
    d3dlib=$(python3 - "$WORK/default.xbe" <<'EOF2'
import struct, sys
d = open(sys.argv[1], "rb").read()
base, n, at = struct.unpack_from("<I", d, 0x104)[0], *struct.unpack_from("<II", d, 0x160)
libs = {}
for i in range(n if 0 < n < 64 else 0):
    o = at - base + i * 16
    if 0 <= o and o + 16 <= len(d):
        libs[d[o:o + 8].rstrip(b"\0").decode("ascii", "replace")] = struct.unpack_from("<H", d, o + 12)[0]
print(" ".join(f"{k} {v}" for k, v in libs.items() if k.startswith("D3D8")) or "none")
EOF2
)
    say "2/4 binding the title's D3D8 functions (xdk_d3d8.py match; the title links: $d3dlib)"
    case " $d3dlib " in
        *" D3D8 "*) ;;
        *LTCG*) say "    D3D8LTCG: the match's LTCG mode (fingerprints; a few minutes)" ;;
        *) die "the title links no D3D8 library the replacement knows ($d3dlib); --translation builds it with the translation route (experimental)" ;;
    esac
    ltcg=()
    [ -f "$WORK/d3d8_ltcg.json" ] && ltcg=(--ltcg "$WORK/d3d8_ltcg.json")
    python3 -I "$WL/xbox/d3d8/tools/xdk_d3d8.py" match "$WORK/default.xbe" --sigs "$SIGS" --out "$WORK/d3d8" "${ltcg[@]}" \
        > "$WORK/d3d8_match.log" 2>&1 \
        || { tail -n 5 "$WORK/d3d8_match.log" >&2; die "the D3D8 match failed (log: $WORK/d3d8_match.log); --translation builds without the replacement (experimental)"; }
    [ -f "$WORK/d3d8/d3d8_bind.c" ] && [ -f "$WORK/d3d8/d3d8_recomp.json" ] || die "the match wrote no binding"
    say "    $(grep -E 'public bound' "$WORK/d3d8_match.log" | tail -n 1 || tail -n 1 "$WORK/d3d8_match.log")"
    cfg=$(python3 - "$WORK/d3d8/d3d8_recomp.json" "$NAME" "$T/hdd/recomp_seeds.json" <<'EOF'
import json, os, sys
r = json.load(open(sys.argv[1]))
# (the functions earlier runs called with no translation: the runtime's seed file, when a run has made one)
seeds = r.get("seed_functions", []) + ([sys.argv[3]] if os.path.isfile(sys.argv[3]) else [])
print(json.dumps({"name": sys.argv[2], "seed_functions": seeds,
                  "recomp_args": r.get("recomp_args", []), "x87_relaxed": False, "x87_pc53": False,
                  "icall_abi": False, "manual_abi": False, "stack_icall": False}, indent=1))
EOF
)
else
    say "2/4 no binding: the translation route (experimental)"
fi
# XAPI's fibers on either route (xbox/tools/xdk_xapi.py: SwitchToFiber switches stacks, which recompiled code cannot;
# the runtime's run each fiber on a host context of its own): found by the XDK's xapilib signatures (xapi_<build>.json
# in the same database, xdk_xapi.py sigs), bound by address as the title config's manual_functions
rm -rf "$WORK/xapi"
if python3 -I "$WL/xbox/tools/xdk_xapi.py" match "$WORK/default.xbe" --sigs "$SIGS" --out "$WORK/xapi" \
        > "$WORK/xapi_match.log" 2>&1; then
    say "    $(tail -n 1 "$WORK/xapi_match.log")"
else
    say "    XAPI's fibers not bound: $(tail -n 1 "$WORK/xapi_match.log") (a title that uses them crashes in SwitchToFiber)"
fi
if [ -f "$WORK/xapi/xapi_manual.json" ]; then
    cfg=$(printf '%s' "$cfg" | python3 -c 'import json, sys; c = json.load(sys.stdin); c["manual_functions"] = "xapi/xapi_manual.json"; print(json.dumps(c, indent=1))')
fi
printf '%s\n' "$cfg" > "$WORK/$NAME.json"
cat > "$WORK/CMakeLists.txt" <<EOF
# $NAME recompiled for the Wii with WiiLibs (made by xbox/tools/xbox_stage.sh; local only: the XBE stays here, the
# generated code in the build tree, and none of it goes into a repository)
cmake_minimum_required(VERSION 3.20)
project(${NAME}_xbox C)
set(WIILIBS_DIR "$WL" CACHE PATH "WiiLibs checkout")
set(TITLE_XBE "\${CMAKE_CURRENT_SOURCE_DIR}/default.xbe" CACHE FILEPATH "the title's default.xbe")
add_subdirectory(\${WIILIBS_DIR} wiilibs)
# the Direct3D 8 replacement's binding (xdk_d3d8.py match into d3d8/: one wrapper per bound function, the generated
# bodies kept as sub_X_gen through the title config's --exclude-manual), when the route is the replacement
set(title_sources "")
if(EXISTS \${CMAKE_CURRENT_SOURCE_DIR}/d3d8/d3d8_bind.c)
    list(APPEND title_sources \${CMAKE_CURRENT_SOURCE_DIR}/d3d8/d3d8_bind.c)
endif()
# XAPI's fibers (xdk_xapi.py match into xapi/: one native function per bound one, the title config's manual_functions)
if(EXISTS \${CMAKE_CURRENT_SOURCE_DIR}/xapi/xapi_bind.c)
    list(APPEND title_sources \${CMAKE_CURRENT_SOURCE_DIR}/xapi/xapi_bind.c)
endif()
wl_add_xbox_title($NAME XBE \${TITLE_XBE} TITLE_CONFIG \${CMAKE_CURRENT_SOURCE_DIR}/$NAME.json
    RUNTIME WiiLibs::xboxrt_main SOURCES \${title_sources})
if(EXISTS \${CMAKE_CURRENT_SOURCE_DIR}/d3d8/d3d8_bind.c)
    target_link_libraries($NAME PRIVATE wl_xbox_d3d8_guest)
endif()
if(TARGET wl_xboxrt_main)
    target_compile_definitions(wl_xboxrt_main PRIVATE WL_XB_TITLE_NAME="$NAME")
endif()
EOF

# ---- 3. the Wii build: the recompile (most of the time on a first build) and the DOL
B=$WORK/build-wii
say "3/4 recompiling and building for the Wii in $B (a first build takes several minutes)"
cmake -S "$WORK" -B "$B" -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA" -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Wii.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DWIILIBS_DIR="$WL" > "$WORK/build-wii.cfg.log" 2>&1 \
    || { tail -n 10 "$WORK/build-wii.cfg.log" >&2; die "cmake could not configure (log: $WORK/build-wii.cfg.log)"; }
start=$(date +%s)
# (the title's target alone: its recompiled code, the libraries it links and its .dol; not the rest of WiiLibs)
cmake --build "$B" --target "$NAME" -j "$JOBS" > "$WORK/build-wii.log" 2>&1 \
    || { grep -E -m 5 'error|Error' "$WORK/build-wii.log" >&2 || tail -n 10 "$WORK/build-wii.log" >&2
         die "the build failed (log: $WORK/build-wii.log)"; }
[ -s "$B/$NAME.dol" ] || die "the build made no $NAME.dol"
say "    $NAME.dol, $(stat -c %s "$B/$NAME.dol") bytes, in $(( $(date +%s) - start )) s"
# (the layout the build chose: a title whose recompiled code is past WL_XBOX_MEM1_RECOMP_MB has its cold code units in
# MEM2, read at boot from $NAME.mem2: xbox/cmake/XboxTitle.cmake, xbox/tools/xbox_mem2_code.py)
grep -E "^$NAME: (recompiled code|MEM1's image)" "$WORK/build-wii.log" | sed 's/^/xbox_stage:     /' || true

# ---- 4. the staging: the app, the route's switch file
say "4/4 staging"
A=$OUT/apps/$NAME
mkdir -p "$A"
cp "$B/$NAME.dol" "$A/boot.dol"
# the code linked into MEM2 (a big title's): beside the DOL (boot.dol's: boot.mem2), and in the title folder for a
# loader that gives no path (Dolphin booting the DOL itself); the runtime takes the one whose CRC is its DOL's
if [ -s "$B/$NAME.mem2" ]; then
    cp "$B/$NAME.mem2" "$A/boot.mem2"
    cp "$B/$NAME.mem2" "$T/boot.mem2"
    say "    boot.mem2 ($(stat -c %s "$B/$NAME.mem2") bytes: the code in MEM2) beside boot.dol and in xbox/$NAME/"
else
    rm -f "$A/boot.mem2" "$T/boot.mem2"
fi
ver=$(git -C "$WL" rev-parse --short HEAD 2> /dev/null || echo unknown)
route_text=$([ $ROUTE = d3d8 ] && echo "the Direct3D 8 replacement" || echo "the translation (experimental)")
cat > "$A/meta.xml" <<EOF
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<app version="1">
  <name>$NAME (Xbox, recompiled)</name>
  <coder>WiiLibs</coder>
  <version>$ver</version>
  <release_date>$(date +%Y%m%d%H%M%S)</release_date>
  <short_description>$NAME recompiled from its XBE</short_description>
  <long_description>The Xbox title in sd:/xbox/$NAME, recompiled for the Wii with WiiLibs (graphics: $route_text). The log is written to sd:/xbox/$NAME/logs.</long_description>
</app>
EOF
if [ $ROUTE = d3d8 ]; then : > "$T/d3d8"; else rm -f "$T/d3d8"; fi
if [ $CLEAN = 1 ]; then rm -rf "$B"; say "    the build tree is removed (--clean)"; fi
say "done: copy the contents of $OUT onto the SD card's root ($(du -sh "$OUT" 2> /dev/null | cut -f1)):"
say "    apps/$NAME/ (boot.dol, meta.xml$([ -s "$A/boot.mem2" ] && echo ", boot.mem2")) and xbox/$NAME/ (the title folder)"
