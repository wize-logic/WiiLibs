# Following ps2-web-recomp upstream

WiiLibs recompiles PS2 titles with [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp)'s recompiler
and runtime, vendored pristine in `ps2/recomp/` with WiiLibs' fixes as patch files beside it. This is the
procedure for taking an upstream update: refresh the copy, re-apply the patches, find out what the update
means for WiiLibs (a research brief per area, one reviewer each), make the WiiLibs changes,
test, and record that the range was triaged. `ps2/tools/ps2recomp_sync.py` does the mechanical parts; it needs
only Python 3.9+ and git. It is a fork of `xbox/tools/xboxrecomp_sync.py` (xbox/recomp/SYNC.md) and follows
the same procedure; the two are kept apart.

## The files

| File | What |
|---|---|
| `ps2/recomp/UPSTREAM.json` | **state**: the commit the vendored copy is at (`vendored`: full SHA, date, subject), the commit triaged up to (`triaged`: everything before it has been read and decided), the history of earlier cursors, and the git blob id of every vendored file |
| `ps2/recomp/upstream_map.json` | **policy**: research areas (glob to area) and rules (glob to `vendored`, `patched`, `port`, `concept` or `ignore`, with the WiiLibs files (`wl`) and ctest names (`wl_tests`) that depend on the path). First match wins |
| `ps2/recomp/patches/NNNN-name.patch` | WiiLibs' changes to upstream code, as `git format-patch` files with a message written to be sent upstream; applied in the build tree by `ps2/cmake/Ps2Recomp.cmake`, never to the vendored copy |
| `ps2/recomp/NOTICE` | WiiLibs' own: the licences of the copy (MIT; the IPU tables keep Play!'s BSD notice, `runtime/src/ipu/NOTICE`) |
| `build/ps2recomp_sync/upstream.git` | the cache clone `fetch` makes (gitignored); synced commits are pinned under `refs/wl-sync/` |

Upstream has no releases or tags: the state records full SHAs, and the commit subjects are the notes.

What is vendored and what is built: everything upstream has but `web/` and `docs/media/` is vendored, so
the copy stays whole. WiiLibs' build (`ps2/CMakeLists.txt`) compiles the recompilers (`ps2_eerecomp`,
`ps2_vurecomp`), the runtime (`wl_ps2rt`: every `runtime/src/**/*.cpp` but the wgpu renderer
`runtime/src/gs/gpu/`) and, per title, `host/main.cpp` as a headless runner (`ps2/cmake/Ps2Title.cmake`).
Upstream's `CMakeLists.txt`, `host/window.cpp` (SDL), `host/web.cpp` and the wgpu renderer are vendored and
not built: there is no wgpu, SDL or browser on the Wii. A new upstream tool or host file has to be added to
`ps2/CMakeLists.txt` by hand (the map says so on upstream's `CMakeLists.txt`).

## How patches are applied

At configure time `ps2/cmake/Ps2Recomp.cmake` copies the vendored tree into `<build>/ps2/recomp-src.tmp`,
applies `ps2/recomp/patches/[0-9][0-9][0-9][0-9]-*.patch` in file-name order with `git apply`, and moves into
`<build>/ps2/recomp-src` only the files whose content changed (so a rebuild recompiles what a patch touches).
A patch that does not apply stops the configure with git's message. A changed vendored file or patch, or a
patch added or removed, re-runs the configure by itself.

Patch numbers are ranges, one per owner, so people working at once never pick the same number:
0001-0019 build and tooling, 0020-0049 big-endian, 0050-0079 boot, 0080-0099 the Wii host, 0100-0109 the
disc, 0110-0119 video, 0120-0129 conformance fixes. Gaps are normal. Patches in different ranges may touch
the same file; they apply in number order, so a later range's patch is written on top of the earlier ones.

## Working on patches

    python3 ps2/tools/ps2recomp_sync.py patch-repo <dir>   # the copy + every patch, one commit each
    # in that repository: edit, build, test; one commit per change, an upstream-style message
    python3 ps2/tools/ps2recomp_sync.py export-patches <dir> --start 20 --end 49

To change an existing patch, squash the fix into its commit (`git commit --fixup <sha>`, then `git rebase -i
--autosquash upstream`); a new change is a new commit, anywhere after the patches it builds on.

`export-patches --start N --end M` writes only the range N..M. Each commit is matched to the patch it came
from (the commit `patch-repo` made for it, else its subject, a long one unfolded, else its diff). In the range,
an unchanged patch's file stays byte for byte, an edited patch keeps its file name, a new commit takes the next
free number after the commit before it (`NNNN-slug.patch`), and a patch whose commit is gone is deleted.
Every patch outside the range must be unchanged, and its file is left alone; an edit to one is refused. When
the new commits do not fit between the old numbers, the range is numbered afresh from N, and refused when it
does not fit in N..M. Nothing is written unless the whole series, applied in number order with `git apply`
(as `ps2/cmake/Ps2Recomp.cmake` does), gives the repository's HEAD: a commit that needs a later-numbered patch
under it is reported, not exported. Without `--start` the whole series is one range, 0001-9999, old names
kept; `--renumber` numbers a range afresh from its first number. Then mark each upstream file a patch touches
`patched` in `upstream_map.json` (`check-map` lists the ones missing).

To build a title in the patch repository the upstream way: `cmake -S <repo> -B <repo>/build/tools -G Ninja
-DCMAKE_BUILD_TYPE=Release` (no `third_party/wgpu-native`: the software GS); in WiiLibs it is
`ps2/tools/ps2_recomp.py` (ps2/README.md).

## The procedure

1. **See where things stand.**

       python3 ps2/tools/ps2recomp_sync.py fetch          # clone or update the cache clone
       python3 ps2/tools/ps2recomp_sync.py status         # behind by N commits; copy and patches ok?

   `status` fails if the vendored copy was edited (it must stay pristine: move the change into a
   patch), a file not upstream's sits in `ps2/recomp/`, or a patch no longer applies to it.

2. **Write the brief.**

       python3 ps2/tools/ps2recomp_sync.py brief -o build/ps2recomp_sync/brief.md \
           --split-dir build/ps2recomp_sync/briefs

   Default range: `triaged` to upstream's head (`--from`/`--to` for another). The brief has a summary by
   area, **licence flags**, what happens to the vendored copy and whether each patch still applies to the
   new upstream, mapping health (renames, deletions, files no rule covers), then one section per area: its
   commits, its files with what they map to (the WiiLibs files affected, the tests that cover them, the
   patches that touch them) and the questions its reviewer must answer. `--split-dir` writes the same per
   area (`brief_<area>.md`), each self-contained, one per reviewer.

   Licence flags: **BLOCK** for GPL/LGPL text in a code file's header or a file an upstream NOTICE lists as
   GPL: never copy its text or structure into WiiLibs (MIT); take facts and cite a public source. PCSX2 is
   GPL: a file that says it comes from PCSX2 is at least **REVIEW**. **REVIEW** also for a code file that
   cites Play! or another emulator, says it is adapted or derived from something, carries another
   copyright, or adds a dependency. **INFO** for licence and attribution files. The flags are a triage
   list, not legal advice.

3. **Hand the brief to reviewers, one per area.** Give each reviewer its `brief_<area>.md` and
   this instruction:

   > You are researching one area of a ps2-web-recomp upstream update for WiiLibs. Read the brief
   > (`brief_<area>.md`) and the upstream changes it lists (`git -C build/ps2recomp_sync/upstream.git
   > show <sha>`, or the files at the new commit). Answer every question in the brief with evidence:
   > upstream file:line at the new commit, a command you ran and its output, or a measurement. List
   > the WiiLibs changes you propose, file by file, and what you could not settle. Do not edit the
   > vendored copy (ps2/recomp/); changes to upstream code are patches. Never copy text from a file
   > flagged BLOCK.

   Every area checks the same two things first: does the change assume a **little-endian host** (WiiLibs
   runs on big-endian PowerPC; ps2/docs/big-endian.md), and does it **build with GCC** (powerpc-linux-gnu-g++
   for ppc-be, devkitPPC for the Wii; upstream builds with Clang: patch 0001 is the first such fix).

   | Area | Check | Report |
   |---|---|---|
   | recomp (`recomp/`) | every changed emission: endianness, GCC, a new runtime helper the generated code calls; does a patch touch the same code, or did upstream fix the same bug? | patches to drop, rebase or add; `ctest -R ps2_` results; units written for the reference title |
   | vu (`vurecomp`, `vu_*`) | VU flags, clamping, the micro interpreter and the recompiled programs | the same |
   | runtime-abi (`runtime/include`) | the CPU state and what generated code calls: generated code and runtime must agree | a regenerated title builds and runs |
   | memory, kernel, iop, dma, ipu, gs | guest memory, syscalls and threads, IOP modules, DMAC/VIF/GIF, IPU, the software GS; host threads (the Wii runs one), memory the Wii does not have, the disc and frame hooks (0100-0119) | what the patches and ps2/host must change |
   | gpu, web | not built: does the software path lose something only these now have? | notes |
   | host (`host/`) | new runner options or setup the Wii host's main must follow | ps2/cmake/Ps2Title.cmake, ps2/host/wii |
   | tools (`scripts/`) | port.sh's flow: new steps, files, options | what ps2/tools/ps2_recomp.py must learn |
   | docs, tests, meta, build | gotchas, pinned facts, licence changes, new sources or dependencies | notes; map rules to add |

4. **Merge the vendored copy.**

       python3 ps2/tools/ps2recomp_sync.py merge            # dry run: files added/changed/removed, patches
       python3 ps2/tools/ps2recomp_sync.py merge --apply    # (alias: apply) write it; UPSTREAM.json "vendored" moves

   The copy is pristine, so there is nothing to merge by hand: every upstream file mapped `vendored` or
   `patched` is copied as it is at the new commit and files upstream removed are removed. The merge refuses
   a vendored file with GPL text, and reports each patch that no longer applies (the copy is still
   refreshed, so the patches can be fixed against it). New upstream files with no rule are listed: add
   rules (`check-map` must pass).

5. **Fix the patches** that no longer apply, or drop the ones upstream made unnecessary (`patch-repo`, a
   rebase, `export-patches`, above). A dropped patch's number stays free.

6. **Make the WiiLibs changes** the answers call for: `ps2/CMakeLists.txt` for a new source or tool, the
   Wii host, `ps2/tools/ps2_recomp.py` for a new port step, the map.

7. **Test.**

       python3 ps2/tools/ps2recomp_sync.py check-map        # the map covers every upstream file; no stale rule
       python3 ps2/tools/ps2recomp_sync.py test --wii       # integrity, patches, host and ppc-be ctest, Wii build
       python3 ps2/tools/ps2_recomp.py ~/ps2-titles/<title> --out <scratch>   # the reference title

   The ctests: `ps2_recomp_sync` (this tool), `ps2_upstream_*` (upstream's `tests/*.py` on WiiLibs'
   `ps2_eerecomp`), `ps2_smoke` (a synthetic MIPS program recompiled, built with `wl_ps2rt` and run, host and
   ppc-be).

8. **Record the triage**, in the same commit as the work it records:

       python3 ps2/tools/ps2recomp_sync.py advance --to <sha> --note "what was decided"

   `advance` refuses while the copy is not at that commit's vendored content or a patch does not apply.

## State

Vendored and triaged at e026b97 (2026-10-29, "Native window title counts VU1 calls the interpreter runs"),
upstream's head on 2026-11-02. `check-map`: 110 upstream files, all mapped; 107 vendored; `web/shell.html`
and `docs/media/*` ignored. `runtime/src/ipu/NOTICE` (Play!'s BSD notice for the IPU tables) was in the
copy but missing from UPSTREAM.json; `merge --apply` recorded it.

Reference title (Tekken 5, USA, by `ps2_recomp.py` with GCC 13 and patch 0001, as stock upstream with Clang):
14 units, a code window at 0x488000 (0x4000), one exploring round (3600 frames, no new entry points), thread 1
waiting at 0x0010F3E8, 66 primitives drawn, every frame one flat colour.
