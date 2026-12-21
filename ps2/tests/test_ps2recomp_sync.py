#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for ps2/tools/ps2recomp_sync.py against a synthetic upstream git repository.

An upstream with a recompiler, a runtime, a browser page, a GPL-free licence and a BSD NOTICE is
vendored into a scratch WiiLibs tree with two patches from two owners' number ranges; then upstream
moves on (an edit, a rename, a GPL file, a PCSX2 mention, an unmapped file), and the tool must brief
it, refresh the pristine copy, re-apply the patches, refuse what it must refuse, export one range's
patches without touching the other's and record the triage. Needs git.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
SYNC = HERE.parent / "tools" / "ps2recomp_sync.py"

CODEGEN = "".join(f"line {i}\n" for i in range(1, 41))
RUNTIME = "".join(f"rt {i}\n" for i in range(1, 41))


def sh(cwd, *args, check=True):
    env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t", GIT_COMMITTER_NAME="t",
               GIT_COMMITTER_EMAIL="t@t", GIT_CEILING_DIRECTORIES=str(Path(cwd).parent))
    r = subprocess.run(args, cwd=cwd, capture_output=True, text=True, env=env)
    if check and r.returncode != 0:
        raise AssertionError(f"{args} failed ({r.returncode}):\n{r.stdout}\n{r.stderr}")
    return r


def write(root, rel, text):
    p = Path(root) / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)


MAP = {
    "schema": 1,
    "upstream": {"name": "up", "url": "file:///nonexistent", "branch": "main", "license": "MIT"},
    "vendor_dir": "ps2/recomp",
    "areas": [{"path": "LICENSE", "area": "meta"}, {"path": "**/NOTICE", "area": "meta"},
              {"path": "README.md", "area": "docs"}, {"path": "recomp/**", "area": "recomp"},
              {"path": "runtime/src/gs/**", "area": "gs"}, {"path": "runtime/**", "area": "runtime-abi"},
              {"path": "web/**", "area": "web"}],
    "rules": [{"upstream": "web/**", "kind": "ignore"},
              {"upstream": "recomp/codegen.cpp", "kind": "patched", "wl": ["ps2/recomp/patches/"],
               "wl_tests": ["ps2_smoke"]},
              {"upstream": "runtime/src/gs/gs.cpp", "kind": "patched"},
              {"upstream": "recomp/**", "kind": "vendored"},
              {"upstream": "runtime/**", "kind": "vendored"},
              {"upstream": "LICENSE", "kind": "vendored"},
              {"upstream": "README.md", "kind": "vendored"}],
}


def make_patch(td, name, rel, before, after, subject, dest):
    """A patch made the way SYNC.md says: a git repository of the file, one commit."""
    work = Path(td) / ("pw-" + name)
    write(work, rel, before)
    sh(work, "git", "init", "-q", "-b", "main")
    sh(work, "git", "add", "-A")
    sh(work, "git", "commit", "-qm", "base")
    write(work, rel, after)
    sh(work, "git", "commit", "-qam", subject + "\n\nWhy it is needed.")
    sh(work, "git", "format-patch", "-q", "-N", "--zero-commit", "-o", str(work / "out"), "HEAD~1")
    next((work / "out").glob("*.patch")).rename(dest / name)


class SyncTest(unittest.TestCase):
    def setUp(self):
        self.td = Path(tempfile.mkdtemp(prefix="wl-ps2sync-test-"))
        self.up = self.td / "up"
        self.wl = self.td / "wl"
        self.up.mkdir()
        sh(self.up, "git", "init", "-q", "-b", "main")
        write(self.up, "recomp/codegen.cpp", CODEGEN)
        write(self.up, "recomp/elf.cpp", "".join(f"e {i}\n" for i in range(30)))
        write(self.up, "runtime/src/gs/gs.cpp", RUNTIME)
        write(self.up, "runtime/src/ipu/NOTICE", "BSD 2-Clause, Play!\n")
        write(self.up, "web/shell.html", "<html></html>\n")
        write(self.up, "LICENSE", "MIT License\n\nCopyright (c) 2026 Samir Nuri\n")
        write(self.up, "README.md", "# up\n")
        sh(self.up, "git", "add", "-A")
        sh(self.up, "git", "commit", "-qm", "First")
        self.c1 = sh(self.up, "git", "rev-parse", "HEAD").stdout.strip()
        vend = self.wl / "ps2" / "recomp"
        self.patches = vend / "patches"
        self.patches.mkdir(parents=True)
        (vend / "upstream_map.json").write_text(json.dumps(MAP, indent=1))
        make_patch(self.td, "0001-line-five.patch", "recomp/codegen.cpp", CODEGEN,
                   CODEGEN.replace("line 5\n", "line 5 WiiLibs\n"), "recomp: change line 5", self.patches)
        make_patch(self.td, "0110-frame-hook.patch", "runtime/src/gs/gs.cpp", RUNTIME,
                   RUNTIME.replace("rt 9\n", "rt 9 hook\n"), "gs: a frame hook", self.patches)

    def tearDown(self):
        shutil.rmtree(self.td, ignore_errors=True)

    def sync(self, *args, check=True):
        r = subprocess.run([sys.executable, str(SYNC), "--wl-root", str(self.wl), "--repo", str(self.up), *args],
                           capture_output=True, text=True)
        if check and r.returncode != 0:
            raise AssertionError(f"sync {args} exited {r.returncode}:\n{r.stdout}\n{r.stderr}")
        return r

    def state(self):
        return json.loads((self.wl / "ps2/recomp/UPSTREAM.json").read_text())

    def upstream_moves_on(self):
        write(self.up, "recomp/codegen.cpp", CODEGEN.replace("line 30\n", "line 30 upstream\n"))
        sh(self.up, "git", "mv", "recomp/elf.cpp", "recomp/elf_reader.cpp")
        write(self.up, "runtime/src/spu.cpp", "// Copyright (c) someone else\n// GNU General Public License v3\n")
        write(self.up, "runtime/src/gs/gs.cpp", RUNTIME + "// ported from PCSX2\n")
        write(self.up, "extra/thing.txt", "unmapped\n")
        sh(self.up, "git", "add", "-A")
        sh(self.up, "git", "commit", "-qm", "recomp: rename elf (#7)")
        return sh(self.up, "git", "rev-parse", "HEAD").stdout.strip()

    def test_full_cycle(self):
        vend = self.wl / "ps2" / "recomp"
        out = self.sync("merge", "--to", self.c1).stdout
        self.assertIn("dry run", out)
        self.assertFalse((vend / "UPSTREAM.json").exists())
        out = self.sync("merge", "--to", self.c1, "--apply").stdout
        self.assertIn("0001-line-five.patch: applies", out)
        self.assertIn("0110-frame-hook.patch: applies", out)
        st = self.state()
        self.assertEqual(st["vendored"]["commit"], self.c1)
        self.assertNotIn("release", st["vendored"])                  # upstream has no releases
        self.assertEqual(st["triaged"]["commit"], self.c1)
        self.assertEqual(sorted(st["files"]), ["LICENSE", "README.md", "recomp/codegen.cpp", "recomp/elf.cpp",
                                               "runtime/src/gs/gs.cpp", "runtime/src/ipu/NOTICE"])
        self.assertEqual((vend / "recomp/codegen.cpp").read_text(), CODEGEN)   # pristine
        self.assertFalse((vend / "web").exists())                                 # ignored: not copied
        self.assertEqual(self.sync("status").returncode, 0)
        self.assertEqual(self.sync("check-map").returncode, 0)

        # an edit to the copy is caught; the copy must stay pristine
        (vend / "recomp/elf.cpp").write_text("edited\n")
        r = self.sync("status", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("modified: recomp/elf.cpp", r.stdout)
        r = self.sync("merge", "--to", self.c1, "--apply", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("was edited", r.stderr)
        (vend / "recomp/elf.cpp").write_text("".join(f"e {i}\n" for i in range(30)))
        # a file in the vendor dir that is not upstream's is caught too
        (vend / "stray.txt").write_text("x\n")
        self.assertIn("not vendored: stray.txt", self.sync("status", check=False).stdout)
        (vend / "stray.txt").unlink()
        self.assertEqual(self.sync("status").returncode, 0)

        c2 = self.upstream_moves_on()

        brief = self.sync("brief").stdout
        self.assertIn(f"# ps2-web-recomp upstream brief: {self.c1[:7]}..{c2[:7]}", brief)
        self.assertIn("## Area: recomp", brief)
        self.assertIn("## Area: gs", brief)
        self.assertIn("| BLOCK | `runtime/src/spu.cpp` |", brief)
        self.assertIn("MAPPED AS VENDORED", brief)
        self.assertIn("cites PCSX2", brief)
        self.assertIn("`recomp/elf.cpp` -> `recomp/elf_reader.cpp`", brief)
        self.assertIn("`extra/thing.txt` (area other): decide", brief)
        self.assertIn("| `0001-line-five.patch` | yes | `recomp/codegen.cpp` |", brief)
        self.assertIn("little-endian host", brief)
        split = self.td / "split"
        self.sync("brief", "--split-dir", str(split))
        names = sorted(p.name for p in split.iterdir())
        self.assertIn("brief_recomp.md", names)
        self.assertIn("brief_gs.md", names)
        self.assertIn("This file is the brief for one area, **recomp**", (split / "brief_recomp.md").read_text())

        r = self.sync("advance", "--to", c2, check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("merge --to", r.stderr)

        # the GPL file mapped vendored is refused; as concept the merge goes through
        r = self.sync("merge", "--apply", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("REFUSED", r.stdout)
        mp = json.loads((vend / "upstream_map.json").read_text())
        mp["rules"].insert(0, {"upstream": "runtime/src/spu.cpp", "kind": "concept", "license": "GPL-3.0"})
        (vend / "upstream_map.json").write_text(json.dumps(mp, indent=1))
        out = self.sync("merge", "--apply").stdout
        self.assertIn("A recomp/elf_reader.cpp", out)
        self.assertIn("D recomp/elf.cpp", out)
        self.assertIn("0001-line-five.patch: applies", out)
        self.assertFalse((vend / "runtime/src/spu.cpp").exists())
        self.assertIn("line 30 upstream", (vend / "recomp/codegen.cpp").read_text())
        self.assertEqual(self.state()["vendored"]["commit"], c2)
        self.assertEqual(self.state()["triaged"]["commit"], self.c1)

        r = self.sync("check-map", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("unmapped upstream file: extra/thing.txt", r.stdout)
        mp["rules"].append({"upstream": "extra/**", "kind": "ignore"})
        (vend / "upstream_map.json").write_text(json.dumps(mp, indent=1))
        r = self.sync("check-map", check=False)
        self.assertEqual(r.returncode, 0, r.stdout)

        self.sync("advance", "--to", c2, "--note", "reviewed")
        st = self.state()
        self.assertEqual(st["triaged"]["commit"], c2)
        self.assertEqual(st["history"][0]["commit"], self.c1)

        # upstream changes the line a patch changes: the merge reports it and advance refuses
        write(self.up, "recomp/codegen.cpp", CODEGEN.replace("line 30\n", "line 30 upstream\n")
              .replace("line 5\n", "line 5 upstream\n"))
        sh(self.up, "git", "commit", "-qam", "recomp: line 5")
        c3 = sh(self.up, "git", "rev-parse", "HEAD").stdout.strip()
        r = self.sync("merge", "--apply", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("0001-line-five.patch: DOES NOT APPLY", r.stdout)
        r = self.sync("advance", "--to", c3, check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("patches do not apply", r.stderr)

    def test_check_map_patched_rules(self):
        self.sync("merge", "--to", self.c1, "--apply")
        mp = json.loads((self.wl / "ps2/recomp/upstream_map.json").read_text())
        mp["rules"] = [r for r in mp["rules"] if r["upstream"] != "runtime/src/gs/gs.cpp"]
        mp["rules"].insert(0, {"upstream": "recomp/elf.cpp", "kind": "patched"})
        (self.wl / "ps2/recomp/upstream_map.json").write_text(json.dumps(mp))
        out = self.sync("check-map", check=False).stdout
        self.assertIn("0110-frame-hook.patch changes runtime/src/gs/gs.cpp, which the map does not mark patched", out)
        self.assertIn("recomp/elf.cpp is marked patched but no patch changes it", out)

    def test_patch_repo_round_trip_by_range(self):
        self.sync("merge", "--to", self.c1, "--apply")
        repo = self.td / "pr"
        self.sync("patch-repo", str(repo))
        self.assertIn("line 5 WiiLibs", (repo / "recomp/codegen.cpp").read_text())
        self.assertIn("rt 9 hook", (repo / "runtime/src/gs/gs.cpp").read_text())
        log = sh(repo, "git", "log", "--format=%s").stdout.split("\n")
        self.assertEqual(log[:2], ["gs: a frame hook", "recomp: change line 5"])
        hook_before = (self.patches / "0110-frame-hook.patch").read_text()
        # an owner of the range 0020-0049 adds two commits; only they are written, numbered from 20
        write(repo, "recomp/elf.cpp", "".join(f"e {i}\n" for i in range(30)).replace("e 3\n", "e 3 be\n"))
        sh(repo, "git", "commit", "-qam", "recomp: big-endian elf reads")
        write(repo, "recomp/codegen.cpp", (repo / "recomp/codegen.cpp").read_text().replace("line 20\n", "line 20 be\n"))
        sh(repo, "git", "commit", "-qam", "recomp: big-endian stores")
        out = self.sync("export-patches", str(repo), "--start", "20", "--end", "49").stdout
        names = sorted(p.name for p in self.patches.glob("*.patch"))
        self.assertEqual(names, ["0001-line-five.patch", "0020-big-endian-elf-reads.patch",
                                 "0021-big-endian-stores.patch", "0110-frame-hook.patch"], out)
        self.assertEqual((self.patches / "0110-frame-hook.patch").read_text(), hook_before)
        self.assertIn("line 20 be", (self.patches / "0021-big-endian-stores.patch").read_text())
        self.assertEqual(self.sync("status").returncode, 0)
        # a range too small for its commits is refused
        repo2 = self.td / "pr2"
        self.sync("patch-repo", str(repo2))
        write(repo2, "README.md", "# up, more\n")
        sh(repo2, "git", "commit", "-qam", "docs: a third change")
        r = self.sync("export-patches", str(repo2), "--start", "20", "--end", "21", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("do not fit", r.stderr)
        # without a range the whole series is the range: old names kept, the new commit after the last
        self.sync("export-patches", str(repo2))
        names = sorted(p.name for p in self.patches.glob("*.patch"))
        self.assertEqual(names, ["0001-line-five.patch", "0020-big-endian-elf-reads.patch",
                                 "0021-big-endian-stores.patch", "0110-frame-hook.patch",
                                 "0111-a-third-change.patch"])
        self.assertEqual((self.patches / "0110-frame-hook.patch").read_text(), hook_before)
        # --renumber numbers them afresh from 0001, names after the number kept
        self.sync("export-patches", str(repo2), "--renumber")
        names = sorted(p.name for p in self.patches.glob("*.patch"))
        self.assertEqual(names, ["0001-line-five.patch", "0002-big-endian-elf-reads.patch",
                                 "0003-big-endian-stores.patch", "0004-frame-hook.patch", "0005-a-third-change.patch"])
        self.assertEqual((self.patches / "0004-frame-hook.patch").read_text(), hook_before)

    LONG = ("vu: MAX and MINI compare bits as sign-magnitude integers and pass denormals through to "
            "the lanes")

    def ranged_series(self):
        """Patches in several owners' ranges, one with a subject format-patch folds; vendored."""
        def line(n, tag):
            return CODEGEN.replace(f"line {n}\n", f"line {n} {tag}\n")
        elf = "".join(f"e {i}\n" for i in range(30))
        make_patch(self.td, "0020-be-loads.patch", "recomp/codegen.cpp", CODEGEN, line(16, "be"),
                   "recomp: big-endian loads", self.patches)
        make_patch(self.td, "0050-boot.patch", "recomp/elf.cpp", elf, elf.replace("e 20\n", "e 20 boot\n"),
                   "recomp: boot from the ELF", self.patches)
        make_patch(self.td, "0061-vu-max-mini.patch", "recomp/codegen.cpp", CODEGEN, line(24, "vu"), self.LONG,
                   self.patches)
        make_patch(self.td, "0062-eerecomp-seeds.patch", "recomp/codegen.cpp", CODEGEN, line(32, "seed"),
                   "eerecomp: pointers in the executable's data seed code", self.patches)
        make_patch(self.td, "0080-placement.patch", "runtime/src/gs/gs.cpp", RUNTIME,
                   RUNTIME.replace("rt 30\n", "rt 30 wii\n"), "runtime: let a port place the guest's memories",
                   self.patches)
        head = (self.patches / "0061-vu-max-mini.patch").read_text().split("\n\n", 1)[0]
        self.assertIn("\n ", head)  # the Subject: header is folded
        self.sync("merge", "--to", self.c1, "--apply")
        return self.series()

    def series(self):
        return {p.name: p.read_bytes() for p in self.patches.glob("*.patch")}

    def rebase_autosquash(self, repo):
        env = dict(os.environ, GIT_SEQUENCE_EDITOR="true", GIT_EDITOR="true", GIT_AUTHOR_NAME="t",
                   GIT_AUTHOR_EMAIL="t@t", GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")
        r = subprocess.run(["git", "rebase", "-q", "-i", "--autosquash", "upstream"], cwd=repo, env=env,
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_export_one_range_among_others(self):
        before = self.ranged_series()
        repo = self.td / "pr"
        self.sync("patch-repo", str(repo))
        # no edits: nothing changes, by range or for the whole series
        for args in (("--start", "61", "--end", "79"), ()):
            self.sync("export-patches", str(repo), *args)
            self.assertEqual(self.series(), before, args)
        # the 0061-0079 owner fixes 0061 (a fixup squashed into it) and adds a commit at the top
        write(repo, "recomp/codegen.cpp", (repo / "recomp/codegen.cpp").read_text().replace(
            "line 24 vu\n", "line 24 vu fixed\n"))
        sh(repo, "git", "commit", "-qam", "fixup! " + self.LONG)
        self.rebase_autosquash(repo)
        write(repo, "recomp/elf.cpp", (repo / "recomp/elf.cpp").read_text().replace("e 3\n", "e 3 vu\n"))
        sh(repo, "git", "commit", "-qam", "vu: a third change")
        out = self.sync("export-patches", str(repo), "--start", "61", "--end", "79").stdout
        after = self.series()
        self.assertEqual(sorted(after), sorted(list(before) + ["0063-a-third-change.patch"]), out)
        for name in before:
            if name != "0061-vu-max-mini.patch":
                self.assertEqual(after[name], before[name], name)
        self.assertIn(b"line 24 vu fixed", after["0061-vu-max-mini.patch"])
        self.assertEqual(self.sync("status").returncode, 0)
        # a repository with no record of its commits (made by hand) still matches the folded subject
        repo2 = self.td / "pr2"
        self.sync("patch-repo", str(repo2))
        (repo2 / ".git" / "wl-patches.json").unlink()
        self.sync("export-patches", str(repo2), "--start", "61", "--end", "79")
        self.assertEqual(self.series(), after)

    def test_export_refuses_what_breaks_the_series(self):
        before = self.ranged_series()
        repo = self.td / "pr"
        self.sync("patch-repo", str(repo))
        # a commit for 0020-0049 written on top of 0080's change: as 0021 it would not apply
        write(repo, "runtime/src/gs/gs.cpp", (repo / "runtime/src/gs/gs.cpp").read_text().replace(
            "rt 30 wii\n", "rt 30 wii be\n"))
        sh(repo, "git", "commit", "-qam", "gs: big-endian placement")
        r = self.sync("export-patches", str(repo), "--start", "20", "--end", "49", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("nothing written", r.stderr)
        self.assertEqual(self.series(), before)
        # an edit to another range's patch is refused, not written
        repo2 = self.td / "pr2"
        self.sync("patch-repo", str(repo2))
        write(repo2, "runtime/src/gs/gs.cpp", (repo2 / "runtime/src/gs/gs.cpp").read_text().replace(
            "rt 30 wii\n", "rt 30 wii2\n"))
        sh(repo2, "git", "commit", "-qa", "--amend", "--no-edit")  # HEAD is 0080's commit
        r = self.sync("export-patches", str(repo2), "--start", "61", "--end", "79", check=False)
        self.assertEqual(r.returncode, 1)
        self.assertIn("outside 0061-0079", r.stderr)
        self.assertEqual(self.series(), before)

    def test_fetch_into_the_cache_clone(self):
        def sync_cache(*args, check=True):
            r = subprocess.run([sys.executable, str(SYNC), "--wl-root", str(self.wl), *args],
                               capture_output=True, text=True)
            if check and r.returncode != 0:
                raise AssertionError(f"sync {args} exited {r.returncode}:\n{r.stdout}\n{r.stderr}")
            return r
        r = sync_cache("status", check=False)          # no state yet
        self.assertEqual(r.returncode, 1)
        out = sync_cache("fetch", "--url", str(self.up)).stdout
        self.assertIn("cloned", out)
        cache = self.wl / "build" / "ps2recomp_sync" / "upstream.git"
        self.assertTrue(cache.is_dir())
        sync_cache("merge", "--to", self.c1, "--apply")
        c2 = self.upstream_moves_on()
        out = sync_cache("fetch", "--url", str(self.up)).stdout
        self.assertIn(c2, out)
        out = sync_cache("status").stdout
        self.assertIn("behind by 1 commit(s)", out)
        refs = sh(cache, "git", "for-each-ref", "refs/wl-sync").stdout
        self.assertIn(self.c1, refs)

    def test_test_command_dry_run(self):
        self.sync("merge", "--to", self.c1, "--apply")
        out = self.sync("test", "--dry-run", "--wii").stdout
        self.assertIn("host: ctest", out)
        self.assertIn("ppc-be: ctest", out)
        self.assertIn("WL_PS2_HOST_TOOLS", out)
        self.assertIn("wii: build", out)


if __name__ == "__main__":
    if not shutil.which("git"):
        print("skipped: git not found")
        sys.exit(77)
    unittest.main()
