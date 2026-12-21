#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Follows ps2-web-recomp upstream: refresh the vendored copy, re-apply WiiLibs' patches, brief reviewers.

WiiLibs vendors ps2-web-recomp (https://github.com/snuri00/ps2-web-recomp, MIT) pristine in ps2/recomp/
and keeps its own changes as patch files beside it (ps2/recomp/patches/, applied in the build tree by
ps2/cmake/Ps2Recomp.cmake). Two files there drive this tool:

    UPSTREAM.json       state: the upstream commit the copy is at (full SHA, date, subject), the
                        commit triaged up to (everything before it was read and decided), and the
                        git blob id of every vendored file
    upstream_map.json   policy: research areas, and for every upstream path what WiiLibs does with
                        it -- vendored | patched | port | concept | ignore -- with the WiiLibs files
                        and tests that depend on it

Upstream has no releases or tags: the state records full SHAs only. This is a fork of
xbox/tools/xboxrecomp_sync.py for the PS2 side; the two are kept apart on purpose.

Commands (ps2/recomp/SYNC.md is the procedure):

    status                      the copy's commit, how far upstream has moved, copy integrity,
                                whether the patches apply
    fetch [--url URL]           clone or update the cache clone (build/ps2recomp_sync/upstream.git)
    brief [--from A] [--to B] [-o FILE] [--split-dir DIR]
                                the research brief for A..B (default: triaged..upstream head):
                                commits, files by area with what they map to, licence flags (GPL
                                text, PCSX2/Play! mentions, other copyrights), the patches against B,
                                questions per area and the WiiLibs files affected; --split-dir writes
                                one brief per area for one reviewer each
    merge [--to B] [--apply]    (alias: apply) refresh the pristine copy to B: every upstream file
                                mapped vendored or patched, copied as is; files upstream removed
                                are removed; then the patches are applied to a scratch copy and
                                each failure is reported. Without --apply: a dry run
    check-map                   the map covers every upstream file, no rule is stale, the copy
                                matches the map and UPSTREAM.json, patched files are the ones the
                                patches touch, and the WiiLibs files the map names exist
    test [--dry-run] [--wii]    integrity, patches, then WiiLibs' host and ppc-be builds and ctest
                                (and the Wii build with --wii)
    advance --to B [--note N]   record that A..B was triaged; refuses while the copy is not at B's
                                vendored content or a patch does not apply
    patch-repo DIR              a git repository of the pristine copy with each patch as a commit,
                                for editing the patches (git commit --amend, rebase -i ...)
    export-patches DIR          write that repository's commits back as patches/NNNN-name.patch;
                                --start N [--end M] writes only that range (one owner's): old
                                names kept, new commits on free numbers, other ranges untouched;
                                --renumber numbers the range afresh; nothing is written unless the
                                series applies in number order and gives HEAD

Standard library only (Python 3.9+), plus git on PATH. Upstream is read from a git repository:
--repo, else the cache clone `fetch` makes. Nothing is ever written to --repo except the cache
clone's refs (fetch, and the refs/wl-sync/ pins that keep a synced commit from being collected).
Exit status: 0 ok, 1 a problem was found (or a command failed), 2 bad usage.
"""

from __future__ import annotations

import argparse
import datetime
import email.header
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import OrderedDict, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_WL_ROOT = HERE.parents[1]
VENDOR_KINDS = ("vendored", "patched")
KINDS = ("vendored", "patched", "port", "concept", "ignore")
# Files of the vendor directory that are WiiLibs' own, not upstream's (README.md and LICENSE are upstream's).
OWN_FILES = ("NOTICE", "SYNC.md", "UPSTREAM.json", "upstream_map.json")


class Problem(Exception):
    pass


def git_blob_sha(data: bytes) -> str:
    """The id git gives a blob with this content (`git hash-object`)."""
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def patch_files(patches: Path) -> list[Path]:
    return sorted(patches.glob("[0-9][0-9][0-9][0-9]-*.patch")) if patches.is_dir() else []


# ------------------------------------------------------------------------------------- git

class Repo:
    def __init__(self, path: Path):
        self.path = Path(path)

    def git(self, *args, check=True, binary=False, input=None) -> str | bytes:
        r = subprocess.run(["git", "-C", str(self.path), *args], capture_output=True,
                           input=input)
        if check and r.returncode != 0:
            raise Problem("git %s: %s" % (" ".join(args), r.stderr.decode(errors="replace").strip()))
        return r.stdout if binary else r.stdout.decode("utf-8", "replace")

    def exists(self) -> bool:
        return self.path.exists() and subprocess.run(
            ["git", "-C", str(self.path), "rev-parse", "--git-dir"], capture_output=True).returncode == 0

    def rev(self, ref: str) -> str:
        return self.git("rev-parse", "--verify", "--quiet", ref + "^{commit}", check=False).strip()

    def tree(self, commit: str) -> dict[str, str]:
        """{path: blob id} of every file at commit."""
        out = {}
        for line in self.git("ls-tree", "-r", "-z", commit).split("\0"):
            if not line:
                continue
            meta, path = line.split("\t", 1)
            mode, typ, sha = meta.split()
            if typ == "blob":
                out[path] = sha
        return out

    def blob(self, sha: str) -> bytes:
        return self.git("cat-file", "blob", sha, binary=True)

    def show(self, commit: str, path: str) -> bytes | None:
        r = subprocess.run(["git", "-C", str(self.path), "show", f"{commit}:{path}"], capture_output=True)
        return r.stdout if r.returncode == 0 else None

    def commit_info(self, commit: str) -> dict:
        h, date, subj = self.git("log", "-1", "--format=%H%x1f%cs%x1f%s", commit).strip().split("\x1f", 2)
        return {"commit": h, "date": date, "subject": subj}

    def commits(self, a: str, b: str) -> list[dict]:
        out = self.git("log", "--reverse", "--format=%H%x1f%an%x1f%as%x1f%s", f"{a}..{b}")
        res = []
        for line in out.splitlines():
            h, an, ad, s = line.split("\x1f", 3)
            pr = re.search(r"#(\d+)", s)
            res.append(dict(sha=h, author=an, date=ad, subject=s, pr=pr.group(1) if pr else None,
                            merge=s.startswith("Merge ")))
        return res

    def changed(self, a: str, b: str) -> list[dict]:
        """Files changed a..b, renames detected, with line counts."""
        files, stats = [], {}
        num = self.git("diff", "--numstat", "-M50%", "--no-ext-diff", a, b).splitlines()
        for line in num:
            add, dele, p = line.split("\t", 2)
            if " => " in p:
                if "{" in p:
                    p = re.sub(r"\{(.*?) => (.*?)\}", r"\2", p).replace("//", "/")
                else:
                    p = p.split(" => ")[1]
            stats[p] = (0 if add == "-" else int(add), 0 if dele == "-" else int(dele))
        for line in self.git("diff", "--name-status", "-M50%", "--no-ext-diff", a, b).splitlines():
            parts = line.split("\t")
            st = parts[0]
            if st[0] in "RC":
                files.append(dict(status=st[0], score=int(st[1:] or 100), old=parts[1], path=parts[2]))
            else:
                files.append(dict(status=st[0], score=None, old=None, path=parts[1]))
        for f in files:
            f["add"], f["del"] = stats.get(f["path"], (0, 0))
        return files

    def is_ancestor(self, a: str, b: str) -> bool:
        return subprocess.run(["git", "-C", str(self.path), "merge-base", "--is-ancestor", a, b],
                              capture_output=True).returncode == 0


# ----------------------------------------------------------------------------- map and state

def glob_re(pat: str):
    out, i = "", 0
    while i < len(pat):
        if pat.startswith("**/", i):
            out += "(?:.*/)?"
            i += 3
        elif pat.startswith("**", i):
            out += ".*"
            i += 2
        elif pat[i] == "*":
            out += "[^/]*"
            i += 1
        elif pat[i] == "?":
            out += "[^/]"
            i += 1
        else:
            out += re.escape(pat[i])
            i += 1
    return re.compile("^" + out + "$")


class Rules:
    """First match wins, in file order: the specific rule goes before the general one."""

    def __init__(self, rules: list, key: str):
        self.rules = [(glob_re(r[key]), r) for r in rules]

    def match(self, path: str):
        for rx, r in self.rules:
            if rx.match(path):
                return r
        return None


def load_json(path: Path):
    with open(path, encoding="utf-8") as f:
        return json.load(f, object_pairs_hook=OrderedDict)


def save_json(path: Path, data) -> None:
    tmp = path.with_suffix(path.suffix + ".tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=1)
        f.write("\n")
    tmp.replace(path)


class Ctx:
    def __init__(self, args):
        self.wl = Path(args.wl_root).resolve()
        self.vendor = self.wl / "ps2" / "recomp"
        self.state_path = Path(args.state).resolve() if args.state else self.vendor / "UPSTREAM.json"
        self.map_path = Path(args.map).resolve() if args.map else self.vendor / "upstream_map.json"
        self.cache = self.wl / "build" / "ps2recomp_sync" / "upstream.git"
        self.repo = Repo(Path(args.repo).resolve() if args.repo else self.cache)
        self.mp = load_json(self.map_path)
        self.state = load_json(self.state_path) if self.state_path.exists() else None
        self.rules = Rules(self.mp["rules"], "upstream")
        self.areas = Rules(self.mp["areas"], "path")
        self.patches_dir = Path(args.patches).resolve() if getattr(args, "patches", None) else self.vendor / "patches"

    def need_state(self):
        if not self.state:
            raise Problem(f"no state file {self.state_path}: vendor first (merge --to <commit> --apply)")
        return self.state

    def need_repo(self):
        if not self.repo.exists():
            raise Problem(f"no upstream repository at {self.repo.path}: run `fetch` (or pass --repo)")
        return self.repo

    def head(self) -> str:
        branch = self.mp["upstream"].get("branch", "main")
        for ref in (branch, f"refs/heads/{branch}", f"origin/{branch}", "HEAD"):
            h = self.repo.rev(ref)
            if h:
                return h
        raise Problem(f"cannot find branch {branch} in {self.repo.path}")

    def resolve(self, ref: str | None, default: str | None) -> str:
        ref = ref or default
        if not ref:
            raise Problem("no commit given")
        h = self.repo.rev(ref)
        if not h:
            raise Problem(f"unknown commit {ref} in {self.repo.path} (run `fetch`?)")
        return h

    def kind(self, path: str) -> str:
        r = self.rules.match(path)
        return r["kind"] if r else "UNMAPPED"

    def area(self, path: str) -> str:
        a = self.areas.match(path)
        return a["area"] if a else "other"

    def vendored_set(self, tree: dict[str, str]) -> dict[str, str]:
        return {p: b for p, b in tree.items() if self.kind(p) in VENDOR_KINDS}

    def patches(self) -> list[Path]:
        return patch_files(self.patches_dir)


def patch_touches(patch: Path) -> list[str]:
    """Paths a patch modifies or creates (a/ b/ prefixes stripped)."""
    out = []
    for line in patch.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"^diff --git a/(\S+) b/(\S+)$", line)
        if m:
            out.append(m.group(2))
    return out


def patch_subject(patch: Path | str) -> str:
    """A patch's subject as `git log --format=%s` gives it: the Subject: header unfolded (format-patch
    folds a long one onto continuation lines), RFC 2047 words decoded, the [PATCH] tag removed."""
    text = patch if isinstance(patch, str) else patch.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if not line.strip():
            break  # the end of the mail header
        if line.startswith("Subject:"):
            value = line[len("Subject:"):]
            for cont in lines[i + 1:]:
                if cont[:1] not in (" ", "\t"):
                    break
                value += cont
            try:
                value = str(email.header.make_header(email.header.decode_header(value)))
            except (ValueError, LookupError, UnicodeDecodeError):
                pass
            value = re.sub(r"\s+", " ", value).strip()
            return re.sub(r"^\[PATCH[^\]]*\]\s*", "", value).strip()
    return patch.stem if isinstance(patch, Path) else ""


def try_patches(files: dict[str, bytes], patches: list[Path]) -> list[dict]:
    """Apply the patches, in order, to a scratch tree of files; one result per patch."""
    results = []
    with tempfile.TemporaryDirectory(prefix="wl-p2s-") as td:
        root = Path(td) / "tree"
        root.mkdir()
        for rel, data in files.items():
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(root.parent))
        for p in patches:
            chk = subprocess.run(["git", "apply", "--check", "--whitespace=nowarn", str(p)],
                                 cwd=root, env=env, capture_output=True, text=True)
            if chk.returncode == 0:
                subprocess.run(["git", "apply", "--whitespace=nowarn", str(p)], cwd=root, env=env,
                               capture_output=True, text=True, check=True)
                results.append(dict(patch=p.name, ok=True, detail=""))
            else:
                results.append(dict(patch=p.name, ok=False, detail=chk.stderr.strip()))
    return results


# ------------------------------------------------------------------------------- licences

# PCSX2 is GPL-3 (its older code GPL-2/LGPL): never copy its text or structure into WiiLibs (MIT).
LIC_PATTERNS = [
    ("LGPL/GPL text", re.compile(r"\b(LGPL|GPL|Lesser General Public|GNU General Public)\b", re.I)),
    ("cites PCSX2", re.compile(r"\bpcsx2\b", re.I)),
    ("cites Play!", re.compile(r"\bPlay!|jpd002", re.I)),
    ("cites another emulator", re.compile(r"\b(dobiestation|ps2emu|mame|hpsx64)\b", re.I)),
    ("adapted/extracted from", re.compile(r"\b(adapted from|based on|extracted from|ported from|derived from)\b", re.I)),
    ("another copyright", re.compile(r"copyright\s*(\(c\)|©)(?!.*samir nuri)", re.I)),
]
LICENSE_DOC_RX = re.compile(r"^(LICENSE.*|NOTICE|LICENSES/.*|.*/LICENSE.*|.*/NOTICE|CONTRIBUTORS\.md)$")
CODE_EXT = (".c", ".h", ".cpp", ".hpp", ".py", ".sh", ".cmake", ".inc", ".s", ".S", ".js", ".wgsl")


def notice_gpl_paths(repo: Repo, commit: str) -> set[str]:
    """Paths upstream's NOTICE files list as GPL/LGPL (none at the first vendoring)."""
    out = set()
    for path in [p for p in repo.tree(commit) if p == "NOTICE" or p.endswith("/NOTICE")]:
        text = (repo.show(commit, path) or b"").decode("utf-8", "replace")
        for block in re.split(r"\n\s*\n", text):
            if re.search(r"\b(L?GPL|General Public)\b", block):
                out |= set(re.findall(r"\b((?:runtime|recomp|host|scripts|web|tests)/[\w./-]+)", block))
    return out


def licence_flags(ctx: Ctx, a: str, b: str, files: list[dict]) -> list[dict]:
    """BLOCK: LGPL/GPL in a code file's header or listed GPL in an upstream NOTICE (never copy into
    MIT WiiLibs; if such a file is mapped vendored or patched, the copy is refused). REVIEW: a code
    file cites PCSX2, Play! or another emulator, says it is adapted/derived from something, carries
    another copyright, or adds a dependency. INFO: licence and attribution files changed."""
    repo = ctx.repo
    flags = []
    gpl = notice_gpl_paths(repo, a) | notice_gpl_paths(repo, b)
    for f in files:
        p = f["path"]
        kind = ctx.kind(f["old"] or p)
        if kind == "ignore":
            continue
        if LICENSE_DOC_RX.match(p):
            flags.append(dict(path=p, level="INFO", kind=kind,
                              why=f"licence/attribution file changed ({f['status']}): re-read it; mirror "
                                  "new GPL files in upstream_map.json as concept with a licence note"))
        if f["status"] == "D":
            continue
        is_code = p.endswith(CODE_EXT) or p.endswith("CMakeLists.txt")
        if p in gpl:
            flags.append(dict(path=p, level="BLOCK", kind=kind, why="listed GPL/LGPL in an upstream NOTICE"))
            continue
        diff = repo.git("diff", "-U0", "-M50%", a, b, "--", p)
        added = [l[1:] for l in diff.splitlines() if l.startswith("+") and not l.startswith("+++")]
        data = repo.show(b, p)
        head = []
        if data and b"\0" not in data[:4096]:
            head = data.decode("utf-8", "replace").splitlines()[:60]
        hits_h = [n for n, rx in LIC_PATTERNS if any(rx.search(l) for l in head)]
        hits_a = [n for n, rx in LIC_PATTERNS if any(rx.search(l) for l in added)]
        hits = sorted(set(hits_h) | set(hits_a))
        if hits:
            area = ctx.area(p)
            if "LGPL/GPL text" in hits_h and is_code:
                lvl = "BLOCK"
            elif area in ("docs", "meta") or not is_code:
                lvl = "INFO"
            else:
                lvl = "REVIEW"
            why = ", ".join(hits) + (" (in the file header)" if hits_h else " (in added lines)")
            if lvl == "BLOCK" and p not in gpl:
                why += "; not in an upstream NOTICE"
            if lvl == "BLOCK" and kind in VENDOR_KINDS:
                why += "; MAPPED AS VENDORED: change the map to concept, it must not be copied"
            flags.append(dict(path=p, level=lvl, kind=kind,
                              why=("new file: " if f["status"] == "A" else "") + why))
        for l in added:
            if re.search(r"FetchContent|find_package|pip install|apt(-get)? install|git clone|curl |wget |"
                         r"import\s+(numpy|pycdlib|PIL)", l):
                flags.append(dict(path=p, level="REVIEW", kind=kind, why="new dependency line: " + l.strip()[:80]))
                break
    return flags


def vendored_licence_blocks(ctx: Ctx, commit: str, vend: dict[str, str]) -> list[str]:
    """Vendored files at commit that carry LGPL/GPL text or that a NOTICE lists GPL."""
    gpl = notice_gpl_paths(ctx.repo, commit)
    bad = []
    for p, sha in vend.items():
        if p in gpl:
            bad.append(f"{p}: listed GPL/LGPL in a NOTICE")
            continue
        if not p.endswith(CODE_EXT):
            continue
        head = ctx.repo.blob(sha)[:8192].decode("utf-8", "replace").splitlines()[:60]
        if any(LIC_PATTERNS[0][1].search(l) for l in head):
            bad.append(f"{p}: LGPL/GPL text in its header")
    return bad


# -------------------------------------------------------------------------------- questions

# Who should research an area, and what they must answer.
AREA_OWNER = {
    "recomp": "the toolchain (ps2/recomp patches 0001-0019 build, ps2/tools/ps2_recomp.py)",
    "vu": "the toolchain and the runtime (VU0/VU1 programs, vurecomp)",
    "runtime-abi": "the toolchain and the runtime (what generated code calls)",
    "memory": "the runtime (guest memory, dispatch)",
    "kernel": "the runtime (EE kernel, syscalls, threads)",
    "iop": "the runtime (the IOP's high-level modules, SIF, CDVD)",
    "gs": "video (the software GS and its frame hand-off, ps2/host/video)",
    "dma": "the runtime (DMAC, VIF, GIF paths)",
    "ipu": "the runtime (IPU, video playback)",
    "gpu": "nobody on the Wii (the wgpu renderer is not built); a reader for ideas only",
    "host": "the Wii host (ps2/host/wii) and the headless runner",
    "tools": "the toolchain (ps2/tools/ps2_recomp.py, ps2/tools/ps2_disc.py)",
    "docs": "anyone; route findings to the owning area",
    "tests": "the owner of what each test covers",
    "web": "nobody: the browser build is not used",
    "meta": "a licence reviewer",
    "build": "the toolchain (ps2/CMakeLists.txt, ps2/cmake)",
    "other": "whoever adds the map rule",
}

ENDIAN_Q = ("Does it assume a little-endian host: a host pointer cast into guest memory, memcpy of a host "
            "value into guest memory or out of it, a union or byte view of a wider value, bit fields over "
            "guest data? WiiLibs runs on big-endian PowerPC (ps2/docs/big-endian.md).")
GCC_Q = ("Does it compile with GCC (powerpc-linux-gnu-g++ 13, devkitPPC): Clang-only builtins or attributes, "
         "[[clang::musttail]], designated-initializer or vector-extension differences?")

QUESTIONS = {
    "recomp": [
        "For each changed emission (a std::format producing C++), what C++ does it produce now? " + ENDIAN_Q,
        "Does it change a line a WiiLibs patch also changes (see the patch results)? If upstream fixed "
        "the same bug, drop the patch; otherwise rebase it (patch-repo / export-patches).",
        "Does generated code call a runtime function or helper that is new (runtime/include/ps2/generated.hpp)? "
        "It must build in wl_ps2rt on the host, ppc-be and the Wii.",
        "Does `ctest -R ps2_` pass on the host and ppc-be (the smoke test recompiles a synthetic MIPS program)? "
        "Does ps2/tools/ps2_recomp.py on the reference title still write the same number of units?",
    ],
    "vu": [
        "Does VU0/VU1 behaviour change (flags, clamping, the micro interpreter, the recompiled programs)? " + ENDIAN_Q,
        GCC_Q,
    ],
    "runtime-abi": [
        "What changed in runtime/include/ps2 (the CPU state, generated.hpp, memory accessors)? Generated code "
        "and the runtime must agree: regenerate the title after the merge.",
        ENDIAN_Q,
        GCC_Q,
    ],
    "memory": [
        "Does the guest memory model change (layout, mirrors, scratchpad, uncached and TLB windows, MMIO)? " + ENDIAN_Q,
        "Does it reserve or map host memory a Wii does not have (the Wii has 88 MB in all; guest RAM goes in MEM2)?",
    ],
    "kernel": [
        "Which syscalls, thread, semaphore, alarm or interrupt semantics changed? Do they rely on host threads "
        "(the Wii host can run one thread: PS2_ONE_THREAD)?",
        ENDIAN_Q,
    ],
    "iop": [
        "Which IOP modules, RPC servers, SIF or CDVD behaviour changed? Does the disc reader hook "
        "(ps2/host/disc, patches 0100-0109) still cover every read?",
        ENDIAN_Q,
    ],
    "gs": [
        "Does the software GS change (primitives, formats, CLUTs, the frame it presents)? Does the frame hand-off "
        "hook (ps2/host/video, patches 0110-0119) still see every frame?",
        ENDIAN_Q,
    ],
    "dma": ["DMAC, VIF or GIF changes: tag parsing, unpack formats, path arbitration? " + ENDIAN_Q],
    "ipu": ["IPU changes: does a decoder table come from another project (licence flags)? " + ENDIAN_Q],
    "gpu": ["The wgpu renderer is vendored for reference and not built. Does the software GS lose a feature "
            "that only the GPU renderer now has?"],
    "host": [
        "Does upstream's runner (host/main.cpp) take new options or set up the runtime differently? The Wii "
        "host's main (ps2/host/wii) and ps2/cmake/Ps2Title.cmake's runner must follow.",
        "window.cpp and web.cpp are not used: anything there that the runtime now needs from a host?",
    ],
    "tools": [
        "port.sh, disc.py, windows.py, pnach.py: does the port flow change (new steps, files, options)? "
        "ps2/tools/ps2_recomp.py follows port.sh; what must it learn?",
    ],
    "docs": [
        "Does the text record a gotcha, a measured result or a failure mode WiiLibs should know? Note it in "
        "ps2/recomp/SYNC.md's facts or in the owning module's README.",
    ],
    "tests": [
        "What fact does each new test pin? Should WiiLibs' ctest run it (ps2/tests) or pin the same?",
    ],
    "web": ["Ignored (the browser build). Anything here the runtime now depends on?"],
    "meta": [
        "Licence or attribution change: does a NOTICE list a new GPL or BSD source? Mark it concept in "
        "upstream_map.json with a licence note, and update ps2/recomp/NOTICE.",
    ],
    "build": ["Does a build change add a source file, a dependency or an option ps2/CMakeLists.txt must follow?"],
    "other": ["Unclassified: add an area and a rule to upstream_map.json so the next brief files it."],
}


# ------------------------------------------------------------------------------------- brief

def build_brief(ctx: Ctx, a: str, b: str) -> tuple[str, dict]:
    repo = ctx.repo
    cs = repo.commits(a, b)
    files = repo.changed(a, b)
    flags = licence_flags(ctx, a, b, files)
    ia, ib = repo.commit_info(a), repo.commit_info(b)
    patches = ctx.patches()
    touched = {p.name: patch_touches(p) for p in patches}
    vendor_dir = ctx.mp.get("vendor_dir", "ps2/recomp")

    by_area = defaultdict(list)
    for f in files:
        f["area"] = ctx.area(f["path"]) if ctx.area(f["path"]) != "other" else ctx.area(f["old"] or f["path"])
        f["rule"] = ctx.rules.match(f["old"] or f["path"])
        f["patches"] = [n for n, ps in touched.items() if (f["old"] or f["path"]) in ps or f["path"] in ps]
        by_area[f["area"]].append(f)
    commit_areas = {}
    for c in cs:
        names = repo.git("diff-tree", "--no-commit-id", "--name-only", "-r", "-m", "--first-parent",
                         c["sha"]).split()
        commit_areas[c["sha"]] = sorted({ctx.area(n) for n in names})

    tree_b = repo.tree(b)
    vend_b = ctx.vendored_set(tree_b)
    patch_results = try_patches({p: repo.blob(s) for p, s in vend_b.items()}, patches) if patches else []
    vend_changes = [f for f in files if ctx.kind(f["old"] or f["path"]) in VENDOR_KINDS
                    or ctx.kind(f["path"]) in VENDOR_KINDS]

    out = []
    w = out.append
    w(f"# ps2-web-recomp upstream brief: {a[:7]}..{b[:7]}\n")
    w(f"Generated by `ps2/tools/ps2recomp_sync.py brief` on {datetime.date.today().isoformat()}. "
      f"Upstream: {ctx.mp['upstream']['url']} (branch {ctx.mp['upstream'].get('branch', 'main')}).")
    w(f"Range: `{a[:10]}` ({ia['date']}) to `{b[:10]}` ({ib['date']}); {len(cs)} commits "
      f"({sum(1 for c in cs if c['merge'])} merges), {len(files)} files changed "
      f"(+{sum(f['add'] for f in files)} / -{sum(f['del'] for f in files)}).")
    if ctx.state:
        w(f"WiiLibs' vendored copy is at `{ctx.state['vendored']['commit'][:10]}` "
          f"({ctx.state['vendored'].get('date', '')}); triaged up to `{ctx.state['triaged']['commit'][:10]}`.")
    if not repo.is_ancestor(a, b):
        w(f"\n> WARNING: {a[:10]} is not an ancestor of {b[:10]}: upstream history was rewritten or the "
          "range is reversed. The file diff is still exact (tree to tree); the commit list is not.")
    w("")
    w("How to use this brief: one reviewer per area section below. Each answers "
      "every question in its section with evidence (file:line in upstream at the new commit, a test "
      "run, a measurement) and lists the WiiLibs changes it proposes. ps2/recomp/SYNC.md has the "
      "procedure. Upstream has no releases: the commit subjects are the only notes.\n")

    w("## Summary by area\n")
    w("| Area | Owner | Files | +lines | -lines | Kinds | Needs a decision |")
    w("|---|---|---:|---:|---:|---|---:|")
    order = []
    for r in ctx.mp["areas"]:
        if r["area"] not in order:
            order.append(r["area"])
    order.append("other")
    seen = [o for o in order if o in by_area]
    for o in seen:
        fs = by_area[o]
        kinds = defaultdict(int)
        for f in fs:
            kinds[(f["rule"] or {}).get("kind", "UNMAPPED")] += 1
        need = sum(1 for f in fs if f["status"] in "DR" or not f["rule"])
        w(f"| {o} | {AREA_OWNER.get(o, '')} | {len(fs)} | {sum(f['add'] for f in fs)} | "
          f"{sum(f['del'] for f in fs)} | {', '.join('%s x%d' % kv for kv in sorted(kinds.items()))} | {need} |")
    w("")

    w("## Licence flags\n")
    if flags:
        w("| Level | Path | Kind | Why |")
        w("|---|---|---|---|")
        for fl in sorted(flags, key=lambda x: (["BLOCK", "REVIEW", "INFO"].index(x["level"]), x["path"])):
            w(f"| {fl['level']} | `{fl['path']}` | {fl['kind']} | {fl['why']} |")
        w("\nBLOCK: never copy the file's text or structure into WiiLibs (MIT); take facts only, cite a public "
          "source. REVIEW: read the header and the diff before using the change. INFO: licence or attribution "
          "text to re-read.")
    else:
        w("None: no GPL/LGPL text, no PCSX2/Play!/emulator mention, no third-party copyright and no dependency "
          "line was added or changed in this range, and no licence file changed.")
    w("")

    w("## Vendored copy and patches\n")
    if vend_changes:
        w(f"{len(vend_changes)} vendored file(s) change: `merge --to {b[:10]} --apply` brings them over "
          "(a pristine copy, so there is nothing to merge by hand).")
    else:
        w("No vendored file changes in this range.")
    if patch_results:
        w("")
        w("| Patch | Applies to upstream@%s | Touches changed files |" % b[:7])
        w("|---|---|---|")
        changed_paths = {f["path"] for f in files} | {f["old"] for f in files if f["old"]}
        for r in patch_results:
            hit = sorted(set(touched.get(r["patch"], [])) & changed_paths)
            w(f"| `{r['patch']}` | {'yes' if r['ok'] else '**NO**'} | {', '.join('`%s`' % h for h in hit) or '-'} |")
        for r in patch_results:
            if not r["ok"]:
                w(f"\n`{r['patch']}` fails:\n```\n{r['detail'][:1500]}\n```")
        w("\nA patch that touches a changed file needs a look even when it applies: upstream may have fixed "
          "the same thing (drop the patch) or changed what the patch relies on.")
    w("")

    w("## Mapping health\n")
    renames = [f for f in files if f["status"] == "R"]
    deletes = [f for f in files if f["status"] == "D"]
    unmapped = [f for f in files if f["status"] != "D" and not ctx.rules.match(f["path"])]
    w(f"- Renamed upstream: {len(renames)}; deleted: {len(deletes)}; with no mapping rule: {len(unmapped)}.")
    for f in renames:
        w(f"  - R{f['score']} `{f['old']}` -> `{f['path']}` ({ctx.kind(f['old'])} -> {ctx.kind(f['path'])})")
    for f in deletes:
        w(f"  - D `{f['path']}` ({ctx.kind(f['path'])}): "
          + ("merge removes the vendored copy; check nothing in WiiLibs builds it"
             if ctx.kind(f['path']) in VENDOR_KINDS else "check the WiiLibs counterpart still has a source of truth"))
    for f in unmapped:
        w(f"  - `{f['path']}` (area {f['area']}): decide vendored / port / concept / ignore and add a rule")
    w("")

    for ar in seen:
        fs = by_area[ar]
        w(f"## Area: {ar}\n")
        w(f"Owner: {AREA_OWNER.get(ar, '')}.\n")
        cl = [c for c in cs if ar in commit_areas.get(c["sha"], []) and not c["merge"]]
        if cl:
            w(f"Commits touching this area ({len(cl)}):")
            for c in cl:
                w(f"- `{c['sha'][:7]}` {c['subject'][:110]}{' [#%s]' % c['pr'] if c['pr'] else ''} "
                  f"({c['author']}, {c['date']})")
            w("")
        w("| St | Upstream file | +/- | Kind | WiiLibs files affected | Tests | Patches |")
        w("|---|---|---:|---|---|---|---|")
        affected = []
        for f in sorted(fs, key=lambda x: x["path"]):
            r = f["rule"] or {}
            kind = r.get("kind", "UNMAPPED")
            wl = list(r.get("wl", []))
            if kind in VENDOR_KINDS:
                wl.insert(0, f"{vendor_dir}/{f['path']}")
            if r.get("status") == "planned":
                wl = [x + " (planned)" for x in wl]
            affected += wl
            w(f"| {f['status']}{f['score'] or ''} | `{f['path']}`{(' (was `%s`)' % f['old']) if f['old'] else ''} "
              f"| +{f['add']}/-{f['del']} | {kind}{(' [' + r['license'] + ']') if r.get('license') else ''} | "
              f"{', '.join('`%s`' % x for x in wl) or '-'} | {', '.join('`%s`' % t for t in r.get('wl_tests', [])) or '-'} "
              f"| {', '.join('`%s`' % p for p in f['patches']) or '-'} |")
        w("")
        uniq = list(OrderedDict.fromkeys(affected))
        if uniq:
            w("WiiLibs files to check: " + ", ".join(f"`{x}`" for x in uniq) + ".\n")
        w("Questions (answer each, with evidence):")
        for q in QUESTIONS.get(ar, QUESTIONS["other"]):
            w("- [ ] " + q)
        rule_notes = sorted({(f["rule"] or {}).get("notes") for f in fs if (f["rule"] or {}).get("notes")})
        for n in rule_notes:
            w("- Map note: " + n)
        w("")

    w("## Tests to run after the merge\n")
    w("- `python3 ps2/tools/ps2recomp_sync.py test` (integrity, patches, host and ppc-be builds and ctest; "
      "`--wii` adds the Wii build)")
    tests = sorted({t for f in files for t in ((f["rule"] or {}).get("wl_tests", []))})
    if tests:
        w("- Directly affected: " + ", ".join(f"`ctest -R {t}`" for t in tests))
    w("- The reference title, if the recompiler or runtime changed: `ps2/tools/ps2_recomp.py <title folder> "
      "--out <dir>` (units written, the exploring rounds' entry points, the runner's halt line)")
    w("")
    w("## Finishing\n")
    w(f"After the merge, the patch fixes and the WiiLibs changes the answers call for are committed: "
      f"`python3 ps2/tools/ps2recomp_sync.py advance --to {b[:10]} --note \"...\"`, and commit UPSTREAM.json "
      "with that work.")
    data = dict(by_area=by_area, files=files, flags=flags, commits=cs, patch_results=patch_results)
    return "\n".join(out) + "\n", data


# ---------------------------------------------------------------------------------- commands

def integrity(ctx: Ctx) -> tuple[list[str], list[str]]:
    """(modified or missing vendored files, files in the vendor dir that are not accounted for)."""
    st = ctx.need_state()
    bad = []
    for rel, blob in st["files"].items():
        p = ctx.vendor / rel
        if not p.is_file():
            bad.append(f"missing: {rel}")
        elif git_blob_sha(p.read_bytes()) != blob:
            bad.append(f"modified: {rel}")
    extra = []
    for p in sorted(ctx.vendor.rglob("*")):
        if p.is_dir() or "__pycache__" in p.parts:
            continue
        rel = p.relative_to(ctx.vendor).as_posix()
        if rel in st["files"] or rel in OWN_FILES or rel.startswith("patches/"):
            continue
        extra.append(rel)
    return bad, extra


def cmd_status(ctx: Ctx, args) -> int:
    st = ctx.need_state()
    v, t = st["vendored"], st["triaged"]
    print(f"upstream        : {ctx.mp['upstream']['url']} ({ctx.mp['upstream'].get('branch', 'main')})")
    print(f"vendored copy   : {v['commit']} {v.get('date', '')} {v.get('subject', '')}")
    print(f"triaged up to   : {t['commit']} {t.get('date', '')}")
    print(f"vendored files  : {len(st['files'])}; patches: {len(ctx.patches())}")
    rc = 0
    if ctx.repo.exists():
        head = ctx.head()
        if ctx.repo.rev(t["commit"]):
            n = int(ctx.repo.git("rev-list", "--count", f"{t['commit']}..{head}").strip())
            print(f"upstream head   : {head[:12]} ({ctx.repo.path}); behind by {n} commit(s)")
        else:
            print(f"upstream head   : {head[:12]} ({ctx.repo.path}); the triaged commit is not in it (fetch?)")
    else:
        print(f"upstream repo   : none at {ctx.repo.path} (run `fetch`)")
    bad, extra = integrity(ctx)
    if bad or extra:
        rc = 1
        print("copy integrity  : PROBLEMS (the copy must stay pristine; changes go into patches/)")
        for b in bad + [f"not vendored: {e}" for e in extra]:
            print("                  " + b)
    else:
        print("copy integrity  : ok (every file matches UPSTREAM.json)")
    files = {rel: (ctx.vendor / rel).read_bytes() for rel in st["files"] if (ctx.vendor / rel).is_file()}
    for r in try_patches(files, ctx.patches()):
        print(f"patch           : {r['patch']}: {'applies' if r['ok'] else 'DOES NOT APPLY'}")
        if not r["ok"]:
            rc = 1
            print("                  " + r["detail"].replace("\n", "\n                  "))
    return rc


def cmd_fetch(ctx: Ctx, args) -> int:
    url = args.url or ctx.mp["upstream"]["url"]
    repo = ctx.repo
    if not repo.exists():
        if repo.path != ctx.cache:
            raise Problem(f"{repo.path} is not a git repository")
        repo.path.parent.mkdir(parents=True, exist_ok=True)
        r = subprocess.run(["git", "clone", "--bare", "--quiet", url, str(repo.path)])
        if r.returncode:
            raise Problem(f"git clone {url} failed")
        print(f"cloned {url} into {repo.path}")
    elif repo.path == ctx.cache:
        repo.git("fetch", "--quiet", "--prune", url, "+refs/heads/*:refs/heads/*")
        print(f"fetched {url} into {repo.path}")
    else:
        print(f"{repo.path} is not the cache clone: not fetching into it (update it yourself)")
    if ctx.state and repo.path == ctx.cache:
        for key in ("vendored", "triaged"):
            sha = ctx.state[key]["commit"]
            if repo.rev(sha):
                repo.git("update-ref", f"refs/wl-sync/{sha[:12]}", sha)
    print(f"upstream head: {ctx.head()}")
    return 0


def cmd_brief(ctx: Ctx, args) -> int:
    ctx.need_repo()
    st = ctx.state or {}
    a = ctx.resolve(args.frm, (st.get("triaged") or {}).get("commit"))
    b = ctx.resolve(args.to, ctx.head())
    text, data = build_brief(ctx, a, b)
    if args.output:
        Path(args.output).parent.mkdir(parents=True, exist_ok=True)
        Path(args.output).write_text(text, encoding="utf-8")
        print(f"wrote {args.output} ({text.count(chr(10))} lines)")
    elif not args.split_dir:
        sys.stdout.write(text)
    if args.split_dir:
        d = Path(args.split_dir)
        d.mkdir(parents=True, exist_ok=True)
        head = text.split("## Summary by area")[0]
        lic = re.search(r"(## Licence flags\n.*?)(?=\n## )", text, re.S)
        pat = re.search(r"(## Vendored copy and patches\n.*?)(?=\n## )", text, re.S)
        for ar in data["by_area"]:
            sec = re.search(r"(## Area: %s\n.*?)(?=\n## |\Z)" % re.escape(ar), text, re.S)
            body = [head.rstrip() + "\n",
                    f"This file is the brief for one area, **{ar}**. Answer every question below and report: "
                    "findings with evidence (upstream file:line at the new commit, test output, measurements), "
                    "the WiiLibs changes you propose (file by file), and anything you could not settle.\n",
                    sec.group(1) if sec else "", lic.group(1) if lic else ""]
            if ar in ("recomp", "runtime-abi", "vu", "build") and pat:
                body.append(pat.group(1))
            (d / f"brief_{ar}.md").write_text("\n".join(body) + "\n", encoding="utf-8")
        print(f"wrote {len(data['by_area'])} per-area brief(s) to {d}")
    return 0


def cmd_merge(ctx: Ctx, args) -> int:
    repo = ctx.need_repo()
    b = ctx.resolve(args.to, ctx.head())
    info = repo.commit_info(b)
    tree = repo.tree(b)
    unmapped = sorted(p for p in tree if not ctx.rules.match(p))
    vend = ctx.vendored_set(tree)
    old = (ctx.state or {}).get("files", {})
    added = sorted(set(vend) - set(old))
    removed = sorted(set(old) - set(vend))
    changed = sorted(p for p in vend if p in old and vend[p] != old[p])
    print(f"refresh to {b[:12]} ({info['date']}): {len(vend)} vendored files; "
          f"{len(added)} new, {len(changed)} changed, {len(removed)} removed")
    for tag, lst in (("A", added), ("M", changed), ("D", removed)):
        for p in lst:
            print(f"  {tag} {p}")
    rc = 0
    if unmapped:
        print(f"{len(unmapped)} upstream file(s) have no mapping rule (add rules; check-map lists them):")
        for p in unmapped[:20]:
            print(f"  ? {p}")
    blocks = vendored_licence_blocks(ctx, b, vend)
    if blocks:
        print("REFUSED: vendored files with a GPL/LGPL licence (change their rule to concept):")
        for x in blocks:
            print("  " + x)
        return 1
    files = {p: repo.blob(s) for p, s in vend.items()}
    results = try_patches(files, ctx.patches())
    for r in results:
        print(f"  patch {r['patch']}: {'applies' if r['ok'] else 'DOES NOT APPLY'}")
        if not r["ok"]:
            rc = 1
            print("    " + r["detail"].replace("\n", "\n    "))
    if not args.apply:
        print("(dry run: nothing written; pass --apply)")
        return rc
    if ctx.state:
        bad, extra = integrity(ctx)
        if bad and not args.force:
            raise Problem("the vendored copy was edited (" + "; ".join(bad[:5]) + "); move the change into a "
                          "patch, or pass --force to overwrite it")
    for p in removed:
        f = ctx.vendor / p
        if f.exists():
            f.unlink()
        d = f.parent
        while d != ctx.vendor and d.exists() and not any(d.iterdir()):
            d.rmdir()
            d = d.parent
    for p, data in files.items():
        f = ctx.vendor / p
        f.parent.mkdir(parents=True, exist_ok=True)
        if not f.exists() or f.read_bytes() != data:
            f.write_bytes(data)
    st = ctx.state or OrderedDict(schema=1)
    st["schema"] = 1
    st["upstream"] = OrderedDict(name=ctx.mp["upstream"]["name"], url=ctx.mp["upstream"]["url"],
                                 branch=ctx.mp["upstream"].get("branch", "main"))
    st["vendored"] = OrderedDict(commit=b, date=info["date"], subject=info["subject"])
    if "triaged" not in st:
        st["triaged"] = OrderedDict(commit=b, date=info["date"], note="initial vendoring")
    st.setdefault("history", [])
    st["files"] = OrderedDict(sorted(vend.items()))
    save_json(ctx.state_path, st)
    ctx.state = st
    if repo.path == ctx.cache:
        repo.git("update-ref", f"refs/wl-sync/{b[:12]}", b)
    print(f"vendored copy refreshed; {ctx.state_path.name} updated (triage cursor unchanged: run `advance` "
          "after review)")
    if rc:
        print("some patches no longer apply: fix them with `patch-repo` / `export-patches`")
    return rc


def cmd_check_map(ctx: Ctx, args) -> int:
    st = ctx.need_state()
    repo = ctx.need_repo()
    commit = st["vendored"]["commit"]
    if not repo.rev(commit):
        raise Problem(f"the vendored commit {commit[:12]} is not in {repo.path} (run `fetch`)")
    tree = repo.tree(commit)
    problems = []
    unmapped = sorted(p for p in tree if not ctx.rules.match(p))
    for p in unmapped:
        problems.append(f"unmapped upstream file: {p}")
    for r in ctx.mp["rules"]:
        if r["kind"] not in KINDS:
            problems.append(f"rule {r['upstream']}: unknown kind {r['kind']}")
        rx = glob_re(r["upstream"])
        if not any(rx.match(p) for p in tree):
            problems.append(f"stale rule (matches no upstream file): {r['upstream']}")
    vend = ctx.vendored_set(tree)
    if set(vend) != set(st["files"]):
        for p in sorted(set(vend) - set(st["files"])):
            problems.append(f"mapped vendored but not in UPSTREAM.json: {p} (run merge --apply)")
        for p in sorted(set(st["files"]) - set(vend)):
            problems.append(f"in UPSTREAM.json but not mapped vendored: {p}")
    touched = set()
    for p in ctx.patches():
        for t in patch_touches(p):
            touched.add(t)
            if t in tree and ctx.kind(t) != "patched":
                problems.append(f"{p.name} changes {t}, which the map does not mark patched")
    for r in ctx.mp["rules"]:
        if r["kind"] == "patched" and not any(ch in r["upstream"] for ch in "*?") and r["upstream"] not in touched:
            problems.append(f"{r['upstream']} is marked patched but no patch changes it")
        for f in r.get("wl", []):
            if r.get("status") == "planned" or " " in f or "(" in f:
                continue
            # (a pattern names files that must exist: at least one match)
            present = any(ctx.wl.glob(f)) if any(ch in f for ch in "*?[") else (ctx.wl / f).exists()
            if not present:
                problems.append(f"rule {r['upstream']}: WiiLibs file {f} does not exist")
    bad, extra = integrity(ctx)
    problems += [f"copy: {b}" for b in bad] + [f"copy: not vendored: {e}" for e in extra]
    print(f"upstream files at {commit[:10]}: {len(tree)}; mapped {len(tree) - len(unmapped)}; "
          f"vendored {len(vend)}; rules {len(ctx.mp['rules'])}; patches {len(ctx.patches())}")
    for p in problems:
        print("  " + p)
    print("ok" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


def cmd_test(ctx: Ctx, args) -> int:
    steps = [("status (copy integrity, patches)", [sys.executable, str(HERE / "ps2recomp_sync.py"),
                                                   "--wl-root", str(ctx.wl), "status"])]
    bd = ctx.wl / "build" / "ps2recomp_sync"
    for name, extra in (("host", []), ("ppc-be", [f"-DCMAKE_TOOLCHAIN_FILE={ctx.wl}/cmake/powerpc-linux-gnu.cmake",
                                                  f"-DWL_PS2_HOST_TOOLS={bd}/host/ps2"])):
        d = bd / name
        steps += [(f"{name}: configure", ["cmake", "-S", str(ctx.wl), "-B", str(d), "-G", "Ninja"] + extra),
                  (f"{name}: build", ["cmake", "--build", str(d)]),
                  (f"{name}: ctest", ["ctest", "--test-dir", str(d), "--output-on-failure", "-j8"])]
    if args.wii:
        dkp = os.environ.get("DEVKITPRO", "/opt/devkitpro")
        d = bd / "wii"
        steps += [("wii: configure", ["cmake", "-S", str(ctx.wl), "-B", str(d), "-G", "Ninja",
                                      f"-DCMAKE_TOOLCHAIN_FILE={dkp}/cmake/Wii.cmake"]),
                  ("wii: build", ["cmake", "--build", str(d)])]
    for label, cmd in steps:
        print(f"# {label}\n  $ {' '.join(cmd)}", flush=True)
        if not args.dry_run:
            r = subprocess.run(cmd, cwd=ctx.wl)
            if r.returncode:
                print(f"FAILED: {label}")
                return 1
    return 0


def cmd_advance(ctx: Ctx, args) -> int:
    st = ctx.need_state()
    repo = ctx.need_repo()
    b = ctx.resolve(args.to, None)
    vend_b = ctx.vendored_set(repo.tree(b))
    if dict(vend_b) != dict(st["files"]) and not args.force:
        diff = sorted(set(vend_b.items()) ^ set(st["files"].items()))
        raise Problem(f"the vendored copy is not at {b[:10]}'s content ({len(diff)} difference(s), e.g. "
                      f"{diff[0][0]}): run `merge --to {b[:10]} --apply` first")
    bad, extra = integrity(ctx)
    if bad and not args.force:
        raise Problem("the vendored copy was edited: " + "; ".join(bad[:5]))
    files = {rel: (ctx.vendor / rel).read_bytes() for rel in st["files"]}
    failed = [r["patch"] for r in try_patches(files, ctx.patches()) if not r["ok"]]
    if failed and not args.force:
        raise Problem("patches do not apply: " + ", ".join(failed))
    info = repo.commit_info(b)
    st["history"].append(st["triaged"])
    st["triaged"] = OrderedDict(commit=b, date=info["date"], note=args.note or "")
    save_json(ctx.state_path, st)
    if repo.path == ctx.cache:
        repo.git("update-ref", f"refs/wl-sync/{b[:12]}", b)
    print(f"triaged up to {b[:12]} ({info['date']}); commit {ctx.state_path.name} with the work it records")
    return 0


def _git_in(d: Path):
    """git in a scratch repository d, never the enclosing WiiLibs checkout."""
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(d.parent))

    def g(*a, input=None, check=True, raw=False):
        p = subprocess.run(["git", "-C", str(d), *a], env=env, capture_output=True, input=input)
        if p.returncode and check:
            raise Problem(f"git {' '.join(a)}: {p.stderr.decode('utf-8', 'replace').strip()}")
        return p.stdout if raw else p.stdout.decode("utf-8", "replace")
    return g


PATCH_MAP = "wl-patches.json"  # in the patch repository's .git: which commit each patch file became


def _patch_map_path(g, d: Path) -> Path:
    gd = Path(g("rev-parse", "--git-dir").strip())
    return gd if gd.is_absolute() else d / gd


def cmd_patch_repo(ctx: Ctx, args) -> int:
    st = ctx.need_state()
    d = Path(args.dir).resolve()
    if d.exists() and any(d.iterdir()):
        raise Problem(f"{d} exists and is not empty")
    d.mkdir(parents=True, exist_ok=True)
    for rel in st["files"]:
        f = d / rel
        f.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ctx.vendor / rel, f)
    g = _git_in(d)
    g("init", "-q", "-b", "main")
    g("add", "-A")
    g("-c", "user.name=ps2-web-recomp", "-c", "user.email=upstream@ps2-web-recomp", "commit", "-q", "-m",
      f"ps2-web-recomp {st['vendored']['commit'][:12]} (vendored)")
    g("tag", "upstream")
    applied = []
    for p in ctx.patches():
        g("am", "-q", "--keep-cr", "--committer-date-is-author-date", str(p))
        applied.append({"name": p.name, "commit": g("rev-parse", "HEAD").strip()})
    save_json(_patch_map_path(g, d) / PATCH_MAP, {"patches": applied})
    print(f"{d}: tag `upstream` is the pristine copy; {len(applied)} patch commit(s) on top.")
    print(f"edit with git there, then: ps2/tools/ps2recomp_sync.py export-patches {d} --start N --end M")
    return 0


def _slug(subject: str) -> str:
    s = re.sub(r"^[a-z0-9_/-]+:\s*", "", subject.lower())
    s = re.sub(r"[^a-z0-9]+", "-", s).strip("-")
    return s[:48].rstrip("-") or "change"


def _patch_id(g, diff: bytes) -> str:
    out = g("patch-id", "--stable", input=diff).split()
    return out[0] if out else ""


def _number_range(order: list, lo: int, hi: int, renumber: bool) -> list[int] | None:
    """Numbers for one range's commits, in commit order. `order` holds each commit's old number (None for
    a new commit). An old patch keeps its number while the order allows; a new one takes the first free
    number after the commit before it and before the next old patch. None when that cannot be done."""
    if renumber:
        return None
    nums, prev = [], lo - 1
    for i, old in enumerate(order):
        if old is not None and old > prev:
            n = old
        else:
            n = prev + 1
            later = [o for o in order[i + 1:] if o is not None and o > prev]
            if later and n >= min(later):
                return None
        if n > hi:
            return None
        nums.append(n)
        prev = n
    return nums


def _series_applies(g, d: Path, files: dict[str, bytes]) -> str | None:
    """Applies the series (name -> bytes) to `upstream` strictly in number order with `git apply`, as
    ps2/cmake/Ps2Recomp.cmake does; None when the result is HEAD's tree, else what went wrong."""
    with tempfile.TemporaryDirectory(prefix="wl-ps2-series-") as td:
        w = Path(td) / "w"
        pd = Path(td) / "p"
        pd.mkdir()
        g("worktree", "add", "-q", "--detach", str(w), "upstream")
        try:
            gw = _git_in(w)
            for name in sorted(files):
                (pd / name).write_bytes(files[name])
                p = subprocess.run(["git", "apply", "--whitespace=nowarn", str(pd / name)], cwd=w,
                                   capture_output=True, text=True,
                                   env=dict(os.environ, GIT_CEILING_DIRECTORIES=td))
                if p.returncode:
                    return f"{name} does not apply after the patches before it:\n{p.stderr.strip()}"
            gw("add", "-A", "-f")
            got = gw("write-tree").strip()
            want = g("rev-parse", "HEAD^{tree}").strip()
            if got != want:
                diff = gw("diff", "--stat", want, got)
                return f"the series in number order does not give HEAD's tree:\n{diff.rstrip()}"
            return None
        finally:
            g("worktree", "remove", "--force", str(w), check=False)
            g("worktree", "prune", check=False)


def cmd_export_patches(ctx: Ctx, args) -> int:
    """The repository's commits after `upstream` as patch files.

    Each commit is matched to the patch it came from: by the commit patch-repo recorded for it, else
    by subject (unfolded), else by its diff's patch-id. A commit whose patch is unchanged (same diff,
    message and author) keeps that file byte for byte. With --start N [--end M] (one owner's range)
    only that range is written: its old patches keep their file names, new commits take free numbers
    NNNN-slug.patch in commit order, its patches whose commit is gone are deleted, and every patch
    outside the range must be unchanged (left as it is). Without --start the whole series is one
    range, 0001-9999, numbered the same way. --renumber numbers the range's patches afresh from its
    first number (file names after the number kept). Nothing is written unless the new series, applied strictly in number order
    with `git apply`, gives the repository's HEAD."""
    d = Path(args.dir).resolve()
    g = _git_in(d)
    ranged = args.start is not None
    lo, hi = (args.start, args.end or 9999) if ranged else (1, 9999)
    in_range = (lambda n: lo <= n <= hi) if ranged else (lambda n: True)
    old_files = {p.name: p.read_bytes() for p in ctx.patches()}
    old_num = {name: int(name[:4]) for name in old_files}
    old_subj = {name: patch_subject(data.decode("utf-8", "replace")) for name, data in old_files.items()}

    recorded = {}  # commit sha -> patch name, from patch-repo
    mp = _patch_map_path(g, d) / PATCH_MAP
    if mp.exists():
        for e in load_json(mp).get("patches", []):
            if e.get("name") in old_files:
                recorded[e["commit"]] = e["name"]
    old_commit = {name: sha for sha, name in recorded.items()}

    def msg_of(sha):
        return g("log", "-1", "--format=%an <%ae>%n%ad%n%B", sha)

    commits = [ln.split("\x1f", 1) for ln in
               g("log", "--reverse", "--format=%H%x1f%s", "upstream..HEAD").splitlines() if ln]
    pid_of_old = {}
    for name, data in old_files.items():
        pid_of_old.setdefault(_patch_id(g, data), []).append(name)

    taken = set()
    match = {}  # commit sha -> old patch name
    for sha, subj in commits:  # 1: the commit patch-repo made for the patch, untouched
        if sha in recorded and recorded[sha] not in taken:
            match[sha] = recorded[sha]
            taken.add(recorded[sha])
    for sha, subj in commits:  # 2: the same subject (a patch edited, or a repository made by hand)
        if sha not in match:
            name = next((n for n in sorted(old_files) if n not in taken and old_subj[n] == subj), None)
            if name:
                match[sha] = name
                taken.add(name)
    diffs = {}
    for sha, subj in commits:  # 3: the same diff (a patch whose subject was reworded)
        if sha not in match:
            diffs[sha] = g("show", "--format=", sha, raw=True)
            name = next((n for n in sorted(pid_of_old.get(_patch_id(g, diffs[sha]), [])) if n not in taken), None)
            if name:
                match[sha] = name
                taken.add(name)

    def unchanged(sha, name):
        if old_commit.get(name) == sha:
            return True
        if sha not in diffs:
            diffs[sha] = g("show", "--format=", sha, raw=True)
        if _patch_id(g, diffs[sha]) != _patch_id(g, old_files[name]):
            return False
        prev = old_commit.get(name)
        if prev and g("cat-file", "-t", prev, check=False).strip() == "commit":
            return msg_of(prev) == msg_of(sha)
        # no record of the commit: the message and author `git am` would take from the file
        with tempfile.TemporaryDirectory(prefix="wl-ps2-mailinfo-") as td:
            info = g("mailinfo", str(Path(td) / "msg"), str(Path(td) / "diff"), input=old_files[name])
            body = (Path(td) / "msg").read_text(encoding="utf-8", errors="replace").strip()
        f = dict(ln.split(": ", 1) for ln in info.splitlines() if ": " in ln)
        want = f"{f.get('Author', '')} <{f.get('Email', '')}>\n" + (f.get("Subject", "") + "\n\n" + body).strip()
        return g("log", "-1", "--format=%an <%ae>%n%B", sha).strip() == want

    # the range's commits, and a check that nothing outside it moved
    mine, problems = [], []
    for sha, subj in commits:
        name = match.get(sha)
        if name is not None and not in_range(old_num[name]):
            if not unchanged(sha, name) and _render(g, sha, old_files[name]) != old_files[name]:
                problems.append(f"commit {sha[:12]} ({subj}) changes {name}, outside {lo:04d}-{hi:04d}")
            continue
        mine.append((sha, subj, name))
    for name in old_files:
        if not in_range(old_num[name]) and name not in match.values():
            problems.append(f"{name} is outside {lo:04d}-{hi:04d} but no commit carries it any more")
    if problems:
        raise Problem("; ".join(problems) + " (export that range, or every patch without --start)")

    nums = _number_range([old_num[n] if n else None for _, _, n in mine], lo, hi, renumber=args.renumber)
    if nums is None:
        nums = list(range(lo, lo + len(mine)))
        if mine and nums[-1] > hi:
            raise Problem(f"{len(mine)} patches do not fit in {lo:04d}-{hi:04d}")

    new_files = {n: b for n, b in old_files.items() if not in_range(old_num[n])}
    for (sha, subj, name), n in zip(mine, nums):
        if name is not None:
            stem = name.split("-", 1)[1]
            data = old_files[name] if unchanged(sha, name) else _render(g, sha, old_files[name])
        else:
            stem = _slug(subj) + ".patch"
            data = _render(g, sha, None)
        new_files[f"{n:04d}-{stem}"] = data
    why = _series_applies(g, d, new_files)
    if why:
        raise Problem(f"nothing written: {why}\n(reorder the commits so the series applies in number "
                      f"order, or give the range more room)")

    ctx.patches_dir.mkdir(parents=True, exist_ok=True)
    for name in old_files:
        if name not in new_files:
            (ctx.patches_dir / name).unlink()
            print(f"removed {name}")
    for name, data in sorted(new_files.items()):
        if old_files.get(name) != data:
            (ctx.patches_dir / name).write_bytes(data)
            print(f"wrote {ctx.patches_dir / name}")
    return 0


def _render(g, sha: str, old: bytes | None) -> bytes:
    """One commit as format-patch writes it; an old patch's Date line is kept, so a re-export of a
    patch that did not change does not churn its file."""
    data = g("format-patch", "-q", "-N", "--no-signature", "--zero-commit", "--stdout", "-1", sha, raw=True)
    if old is not None:
        m = re.search(rb"^Date: [^\n]*$", old, re.M)
        if m:
            data = re.sub(rb"^Date: [^\n]*$", lambda _m: m.group(0), data, count=1, flags=re.M)
    return data


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog="\n".join(__doc__.splitlines()[1:]))
    ap.add_argument("--wl-root", default=str(DEFAULT_WL_ROOT), help="WiiLibs working tree")
    ap.add_argument("--repo", help="upstream git repository (default: the cache clone "
                                   "build/ps2recomp_sync/upstream.git)")
    ap.add_argument("--state", help="default ps2/recomp/UPSTREAM.json")
    ap.add_argument("--map", help="default ps2/recomp/upstream_map.json")
    ap.add_argument("--patches", help="default ps2/recomp/patches")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status")
    p = sub.add_parser("fetch")
    p.add_argument("--url", help="default: the map's upstream url")
    p = sub.add_parser("brief")
    p.add_argument("--from", dest="frm")
    p.add_argument("--to")
    p.add_argument("-o", "--output")
    p.add_argument("--split-dir")
    for name in ("merge", "apply"):
        p = sub.add_parser(name)
        p.add_argument("--to")
        p.add_argument("--apply", action="store_true", help="write the files (else a dry run)")
        p.add_argument("--force", action="store_true", help="overwrite a vendored copy that was edited")
    sub.add_parser("check-map")
    p = sub.add_parser("test")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--wii", action="store_true", help="also configure and build for the Wii")
    p = sub.add_parser("advance")
    p.add_argument("--to", required=True)
    p.add_argument("--note")
    p.add_argument("--force", action="store_true")
    p = sub.add_parser("patch-repo")
    p.add_argument("dir")
    p = sub.add_parser("export-patches")
    p.add_argument("dir")
    p.add_argument("--start", type=int, help="first patch number of this range (e.g. 20)")
    p.add_argument("--end", type=int, help="last patch number of this range (e.g. 49)")
    p.add_argument("--renumber", action="store_true",
                   help="number the range's patches afresh from its first number")
    args = ap.parse_args(argv)
    if args.cmd == "apply":
        args.apply = True
    try:
        ctx = Ctx(args)
        return {"status": cmd_status, "fetch": cmd_fetch, "brief": cmd_brief, "merge": cmd_merge,
                "apply": cmd_merge, "check-map": cmd_check_map, "test": cmd_test, "advance": cmd_advance,
                "patch-repo": cmd_patch_repo, "export-patches": cmd_export_patches}[args.cmd](ctx, args)
    except Problem as e:
        print(f"ps2recomp_sync: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
