#!/usr/bin/env python3
"""Tests for materialising the pinned ESP-IDF checkout from local objects."""

from __future__ import annotations

import contextlib
import io
import json
import os
import subprocess
import tempfile
import unittest
from unittest import mock
from pathlib import Path

import setup_pinned_idf as pinned


def git(repository: Path, *arguments: str) -> str:
    return subprocess.run(
        ["git", "-c", "protocol.file.allow=always", "-C", str(repository), *arguments],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()


def init(path: Path) -> Path:
    path.mkdir(parents=True)
    git(path, "init", "--quiet")
    git(path, "config", "user.email", "test@example.invalid")
    git(path, "config", "user.name", "Test")
    return path


def commit_file(repository: Path, name: str, text: str) -> str:
    (repository / name).write_text(text, encoding="utf-8")
    git(repository, "add", name)
    git(repository, "commit", "--quiet", "-m", f"{name}: {text.strip()}")
    return git(repository, "rev-parse", "HEAD")


class PinnedIdfTests(unittest.TestCase):
    """upstream -> components/sub -> lib/deep, pinned at two commits."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mosaico-pinned-idf-")
        root = Path(self.temporary.name)
        self.root = root
        deep = init(root / "deep")
        self.d1 = commit_file(deep, "deep.txt", "d1\n")
        sub = init(root / "sub")
        commit_file(sub, "sub.txt", "s0\n")
        git(sub, "submodule", "add", "--quiet", str(deep), "lib/deep")
        git(sub, "commit", "--quiet", "-m", "add deep")
        self.s1 = git(sub, "rev-parse", "HEAD")
        self.d2 = commit_file(deep, "deep.txt", "d2\n")
        git(sub / "lib/deep", "pull", "--quiet", "origin", "HEAD")
        git(sub, "add", "lib/deep")
        git(sub, "commit", "--quiet", "-m", "move deep")
        self.s2 = git(sub, "rev-parse", "HEAD")

        upstream = init(root / "upstream")
        commit_file(upstream, "README", "idf\n")
        git(upstream, "submodule", "add", "--quiet", str(sub), "components/sub")
        git(upstream / "components/sub", "checkout", "--quiet", self.s1)
        git(upstream / "components/sub", "submodule", "update", "--init", "--quiet")
        git(upstream, "add", "components/sub")
        git(upstream, "commit", "--quiet", "-m", "pin s1")
        self.a = git(upstream, "rev-parse", "HEAD")
        git(upstream / "components/sub", "checkout", "--quiet", self.s2)
        git(upstream, "add", "components/sub")
        git(upstream, "commit", "--quiet", "-m", "pin s2")
        self.b = git(upstream, "rev-parse", "HEAD")
        self.upstream, self.sub = upstream, sub

        self.source = root / "source"
        git(root, "clone", "--quiet", str(upstream), str(self.source))
        git(self.source, "submodule", "update", "--init", "--recursive", "--quiet")
        self.source_status = git(self.source, "status", "--porcelain")

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def materialise(self, commit: str, target: Path) -> Path:
        with contextlib.redirect_stdout(io.StringIO()):
            return pinned.materialise(self.source, commit, target)

    def test_creates_the_exact_commit_with_recorded_submodules(self) -> None:
        target = self.root / "cache/esp-idf-a"
        self.materialise(self.a, target)

        self.assertEqual(self.a, git(target, "rev-parse", "HEAD"))
        self.assertEqual(self.s1, git(target / "components/sub", "rev-parse", "HEAD"))
        self.assertEqual(
            self.d1, git(target / "components/sub/lib/deep", "rev-parse", "HEAD")
        )
        pinned.verify_clean(target, self.a)
        manifest = json.loads(
            (target.parent / "esp-idf-a-setup.json").read_text(encoding="utf-8")
        )
        self.assertEqual(self.a, manifest["commit"])
        self.assertEqual(
            {".": self.a, "components/sub": self.s1,
             "components/sub/lib/deep": self.d1},
            {item["path"]: item["commit"] for item in manifest["repositories"]},
        )
        # The source checkout (still at the newer pins) is never modified.
        self.assertEqual(self.source_status, git(self.source, "status", "--porcelain"))
        self.assertEqual(self.b, git(self.source, "rev-parse", "HEAD"))

    def test_rerun_verifies_instead_of_recreating(self) -> None:
        target = self.root / "cache/esp-idf-a"
        self.materialise(self.a, target)
        manifest = target.parent / "esp-idf-a-setup.json"
        before = (target.stat().st_ino, manifest.stat().st_mtime_ns)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            pinned.materialise(self.source, self.a, target)
        self.assertIn("ALREADY PRESENT", output.getvalue())
        self.assertEqual(before, (target.stat().st_ino, manifest.stat().st_mtime_ns))

    def test_existing_target_at_another_commit_is_refused(self) -> None:
        target = self.root / "cache/esp-idf-x"
        self.materialise(self.a, target)
        with self.assertRaisesRegex(pinned.PinnedIdfError, "expected " + self.b):
            self.materialise(self.b, target)

    def test_missing_local_object_fails_without_leftovers(self) -> None:
        # A newer sub commit the source's submodule store has never seen.
        s3 = commit_file(self.sub, "sub.txt", "s3\n")
        git(self.upstream / "components/sub", "fetch", "--quiet", "origin")
        git(self.upstream / "components/sub", "checkout", "--quiet", s3)
        git(self.upstream, "add", "components/sub")
        git(self.upstream, "commit", "--quiet", "-m", "pin s3")
        c = git(self.upstream, "rev-parse", "HEAD")
        # Without this flag git also fetches the new submodule commit.
        git(self.source, "fetch", "--quiet", "--no-recurse-submodules", "origin")

        target = self.root / "cache/esp-idf-c"
        with self.assertRaisesRegex(pinned.PinnedIdfError,
                                    "components/sub .*fetch it there first"):
            self.materialise(c, target)
        self.assertFalse(target.exists())
        self.assertFalse(target.with_name(target.name + ".partial").exists())

    def test_cli_reports_failure(self) -> None:
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            status = pinned.main(["--commit", "0" * 40, "--source", str(self.source),
                                  "--target", str(self.root / "cache/none")])
        self.assertEqual(1, status)
        self.assertIn("setup_pinned_idf:", stderr.getvalue())

    def test_download_creates_independent_exact_checkout_and_submodules(self) -> None:
        target = self.root / "network-cache/esp-idf-a"
        # Exercise the network code against local remotes, including the older
        # recursive submodule pins, without depending on a network service.
        with mock.patch.dict(os.environ, {"GIT_ALLOW_PROTOCOL": "file"}), \
             contextlib.redirect_stdout(io.StringIO()):
            pinned.download(self.a, target, url=str(self.upstream))
        pinned.verify_clean(target, self.a)
        self.assertEqual(self.s1, git(target / "components/sub", "rev-parse", "HEAD"))
        self.assertEqual(self.d1, git(target / "components/sub/lib/deep", "rev-parse", "HEAD"))
        self.assertFalse((target / ".git/objects/info/alternates").exists())
        with contextlib.redirect_stdout(io.StringIO()):
            pinned.download(self.a, target, url=str(self.upstream))
        (target / "README").write_text("changed")
        with self.assertRaisesRegex(pinned.PinnedIdfError, "not clean"):
            pinned.download(self.a, target, url=str(self.upstream))

    def test_download_refuses_symbolic_ref_and_preexisting_partial(self) -> None:
        with self.assertRaisesRegex(pinned.PinnedIdfError, "full 40-character commit"):
            pinned.download("master", self.root / "invalid")
        target = self.root / "partial-idf"
        target.with_name(target.name + ".partial").mkdir()
        with self.assertRaisesRegex(pinned.PinnedIdfError, "incomplete download exists"):
            pinned.download(self.a, target, url=str(self.upstream))


if __name__ == "__main__":
    unittest.main()
