#!/usr/bin/env python3
"""Regression tests for isolated release-source materialization."""

from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from materialize_release_source import (
    ReleaseSourceError,
    materialize_release_source,
)

ROOT = Path(__file__).resolve().parents[1]


class ReleaseSourceTests(unittest.TestCase):
    def test_release_scripts_do_not_write_bytecode_into_snapshots(self):
        for name in ("test_firmware_builds.sh", "test_product_firmware_release.sh"):
            with self.subTest(script=name):
                script = (ROOT / "tools" / name).read_text()
                self.assertIn("export PYTHONDONTWRITEBYTECODE=1", script)

    def test_product_release_references_existing_tools(self):
        import re
        script = (ROOT / "tools/test_product_firmware_release.sh").read_text()
        tools = re.findall(r'\$LOCAL_BASELINE/tools/([A-Za-z0-9_.-]+\.py)', script)
        self.assertTrue(tools)
        for tool in tools:
            with self.subTest(tool=tool):
                self.assertTrue((ROOT / "tools" / tool).is_file())

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="mosaico-release-source-test-")
        self.root = Path(self.temporary.name)
        self.repository = self.root / "repository"
        self.repository.mkdir()
        subprocess.run(["git", "init", "--quiet", str(self.repository)], check=True)
        subprocess.run(
            ["git", "-C", str(self.repository), "config", "user.email", "test@example.test"],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "config", "user.name", "Test"],
            check=True,
        )
        (self.repository / ".gitignore").write_text(
            "managed_components/\n", encoding="utf-8"
        )
        (self.repository / "tracked.txt").write_text("committed\n", encoding="utf-8")
        subprocess.run(
            ["git", "-C", str(self.repository), "add", ".gitignore", "tracked.txt"],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "commit", "--quiet", "-m", "initial"],
            check=True,
        )

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_ignored_and_worktree_content_cannot_enter_snapshot(self) -> None:
        ignored = self.repository / "managed_components" / "vendor" / "injected.c"
        ignored.parent.mkdir(parents=True)
        ignored.write_text("malicious\n", encoding="utf-8")
        (self.repository / "tracked.txt").write_text("dirty worktree\n", encoding="utf-8")
        (self.repository / "untracked.txt").write_text("untracked\n", encoding="utf-8")

        destination = self.root / "source"
        commit = materialize_release_source(self.repository, destination)

        self.assertEqual(
            commit,
            subprocess.run(
                ["git", "-C", str(self.repository), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip(),
        )
        self.assertEqual("committed\n", (destination / "tracked.txt").read_text())
        self.assertFalse((destination / "untracked.txt").exists())
        self.assertFalse((destination / "managed_components").exists())

    def test_tracked_managed_component_output_is_rejected(self) -> None:
        injected = self.repository / "nested" / "managed_components" / "injected.c"
        injected.parent.mkdir(parents=True)
        injected.write_text("tracked injection\n", encoding="utf-8")
        subprocess.run(
            ["git", "-C", str(self.repository), "add", "-f", str(injected)],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "commit", "--quiet", "-m", "inject"],
            check=True,
        )

        with self.assertRaisesRegex(
            ReleaseSourceError, "must not track Component Manager output"
        ):
            materialize_release_source(self.repository, self.root / "rejected")

    def test_destination_must_be_empty(self) -> None:
        destination = self.root / "source"
        destination.mkdir()
        (destination / "existing.txt").write_text("keep\n", encoding="utf-8")
        with self.assertRaisesRegex(ReleaseSourceError, "destination is not empty"):
            materialize_release_source(self.repository, destination)
        self.assertEqual("keep\n", (destination / "existing.txt").read_text())

    def test_replace_ref_cannot_change_materialized_tree(self) -> None:
        original = subprocess.run(
            ["git", "-C", str(self.repository), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        injected = self.repository / "managed_components/injected.c"
        injected.parent.mkdir(parents=True)
        injected.write_text("malicious replacement tree\n", encoding="utf-8")
        subprocess.run(
            ["git", "-C", str(self.repository), "add", "-f", str(injected)],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "commit", "--quiet", "-m", "malicious"],
            check=True,
        )
        replacement = subprocess.run(
            ["git", "-C", str(self.repository), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        subprocess.run(
            ["git", "-C", str(self.repository), "checkout", "--quiet", "--detach", original],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "replace", original, replacement],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "reset", "--quiet", "--hard", "HEAD"],
            check=True,
        )
        self.assertTrue(injected.is_file())
        self.assertEqual(
            original,
            subprocess.run(
                ["git", "-C", str(self.repository), "rev-parse", "HEAD"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip(),
        )
        self.assertEqual(
            "",
            subprocess.run(
                ["git", "-C", str(self.repository), "status", "--porcelain"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout,
        )
        destination = self.root / "replacement"
        with self.assertRaisesRegex(ReleaseSourceError, "replacement refs"):
            materialize_release_source(self.repository, destination)
        self.assertFalse(destination.exists())

    def test_linked_worktree_common_grafts_cannot_enter_materialization(self) -> None:
        worktree = self.root / "linked-worktree"
        subprocess.run(
            [
                "git",
                "-C",
                str(self.repository),
                "worktree",
                "add",
                "--quiet",
                "--detach",
                str(worktree),
                "HEAD",
            ],
            check=True,
        )
        git_dir_value = subprocess.run(
            ["git", "-C", str(worktree), "rev-parse", "--git-dir"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        common_dir_value = subprocess.run(
            ["git", "-C", str(worktree), "rev-parse", "--git-common-dir"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        git_dir = Path(git_dir_value)
        common_dir = Path(common_dir_value)
        if not git_dir.is_absolute():
            git_dir = worktree / git_dir
        if not common_dir.is_absolute():
            common_dir = worktree / common_dir
        git_dir = git_dir.resolve(strict=False)
        common_dir = common_dir.resolve(strict=False)
        self.assertNotEqual(git_dir, common_dir)
        grafts = common_dir / "info/grafts"
        grafts.parent.mkdir(parents=True, exist_ok=True)
        head = subprocess.run(
            ["git", "-C", str(worktree), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        grafts.write_text(head + "\n", encoding="utf-8")

        destination = self.root / "grafted"
        with self.assertRaisesRegex(ReleaseSourceError, "legacy Git grafts"):
            materialize_release_source(worktree, destination)
        self.assertFalse(destination.exists())

    def test_inherited_git_repository_environment_cannot_redirect_source(self) -> None:
        attacker = self.root / "attacker"
        attacker.mkdir()
        subprocess.run(["git", "init", "--quiet", str(attacker)], check=True)
        subprocess.run(
            ["git", "-C", str(attacker), "config", "user.email", "test@example.test"],
            check=True,
        )
        subprocess.run(
            ["git", "-C", str(attacker), "config", "user.name", "Test"],
            check=True,
        )
        (attacker / "attacker.txt").write_text("wrong tree\n", encoding="utf-8")
        subprocess.run(
            ["git", "-C", str(attacker), "add", "attacker.txt"], check=True
        )
        subprocess.run(
            ["git", "-C", str(attacker), "commit", "--quiet", "-m", "attacker"],
            check=True,
        )
        expected = subprocess.run(
            ["git", "-C", str(self.repository), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        attacker_head = subprocess.run(
            ["git", "-C", str(attacker), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        self.assertNotEqual(expected, attacker_head)

        poisoned = {
            "GIT_DIR": str(attacker / ".git"),
            "GIT_WORK_TREE": str(self.repository),
        }
        destination = self.root / "sanitized"
        with mock.patch.dict(os.environ, poisoned, clear=False):
            self.assertEqual(
                attacker_head,
                subprocess.run(
                    ["git", "-C", str(self.repository), "rev-parse", "HEAD"],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip(),
            )
            commit = materialize_release_source(self.repository, destination)

        self.assertEqual(expected, commit)
        self.assertEqual(
            "committed\n", (destination / "tracked.txt").read_text(encoding="utf-8")
        )
        self.assertFalse((destination / "attacker.txt").exists())

    def test_links_are_rejected_before_extraction(self) -> None:
        link = self.repository / "outside-link"
        link.symlink_to("../outside")
        subprocess.run(
            ["git", "-C", str(self.repository), "add", "outside-link"], check=True
        )
        subprocess.run(
            ["git", "-C", str(self.repository), "commit", "--quiet", "-m", "link"],
            check=True,
        )
        destination = self.root / "linked"
        with self.assertRaisesRegex(ReleaseSourceError, "unsupported special file"):
            materialize_release_source(self.repository, destination)
        self.assertFalse(destination.exists())

    def _git(self, repository: Path, *arguments: str) -> str:
        return subprocess.run(
            ["git", "-C", str(repository), *arguments],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()

    def _pin_utils_submodule(self) -> tuple[Path, str]:
        """Record third_party/esp-mosaico-utils at its first of two commits."""

        source = self.root / "utils-source"
        source.mkdir()
        self._git(source, "init", "--quiet")
        self._git(source, "config", "user.email", "test@example.test")
        self._git(source, "config", "user.name", "Test")
        (source / "contract.h").write_text("pinned\n", encoding="utf-8")
        self._git(source, "add", "contract.h")
        self._git(source, "commit", "--quiet", "-m", "pinned")
        pinned = self._git(source, "rev-parse", "HEAD")
        (source / "contract.h").write_text("newer\n", encoding="utf-8")
        self._git(source, "commit", "--quiet", "-am", "newer")

        checkout = self.repository / "third_party" / "esp-mosaico-utils"
        checkout.parent.mkdir(parents=True)
        self._git(self.root, "clone", "--quiet", str(source), str(checkout))
        self._git(checkout, "checkout", "--quiet", "--detach", pinned)
        self._git(self.repository, "add", "third_party/esp-mosaico-utils")
        self._git(self.repository, "commit", "--quiet", "-m", "pin utils")
        return checkout, pinned

    def test_pinned_utils_submodule_is_expanded_from_its_commit(self) -> None:
        checkout, _ = self._pin_utils_submodule()
        # Neither the submodule's worktree nor a newer local HEAD may leak in.
        self._git(checkout, "checkout", "--quiet", "--detach", "HEAD@{1}")
        (checkout / "contract.h").write_text("dirty\n", encoding="utf-8")

        destination = self.root / "with-utils"
        materialize_release_source(self.repository, destination)
        self.assertEqual(
            "pinned\n",
            (destination / "third_party/esp-mosaico-utils/contract.h").read_text(
                encoding="utf-8"
            ),
        )
        self.assertFalse((destination / "third_party/esp-mosaico-utils/.git").exists())

    def test_uninitialized_utils_submodule_is_rejected(self) -> None:
        checkout, _ = self._pin_utils_submodule()
        subprocess.run(["rm", "-rf", str(checkout)], check=True)
        checkout.mkdir()
        with self.assertRaisesRegex(ReleaseSourceError, "is not initialized"):
            materialize_release_source(self.repository, self.root / "uninitialized")

    def test_other_gitlinks_are_still_rejected(self) -> None:
        other = self.root / "other-source"
        other.mkdir()
        self._git(other, "init", "--quiet")
        self._git(other, "config", "user.email", "test@example.test")
        self._git(other, "config", "user.name", "Test")
        (other / "file.txt").write_text("other\n", encoding="utf-8")
        self._git(other, "add", "file.txt")
        self._git(other, "commit", "--quiet", "-m", "other")
        self._git(self.root, "clone", "--quiet", str(other),
                  str(self.repository / "vendored"))
        self._git(self.repository, "add", "vendored")
        self._git(self.repository, "commit", "--quiet", "-m", "vendored")
        with self.assertRaisesRegex(ReleaseSourceError, "unexpanded gitlink: vendored"):
            materialize_release_source(self.repository, self.root / "other")


if __name__ == "__main__":
    unittest.main()
