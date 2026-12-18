#!/usr/bin/env python3
"""Tests of tools/check_gsp_tools.py against a fake esp-gsp-tools cache."""

from __future__ import annotations

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import check_gsp_tools  # noqa: E402

LOCK = Path(__file__).resolve().parent / "gsp_tools.lock.json"


class GspToolsLockTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.cache = Path(self.directory.name)
        self.lock = {"format": 1, "tools": {
            "gspc": {"version": "0.5.0", "hosts": {"macos-aarch64": {}}},
            "sim": {"version": "1.4.0", "hosts": {"macos-aarch64": {}}}}}
        for product, entry in self.lock["tools"].items():
            binary = self.cache / product / f"v{entry['version']}" / "macos-aarch64" / "bin" / product
            binary.parent.mkdir(parents=True)
            binary.write_bytes(product.encode())
            entry["hosts"]["macos-aarch64"]["binary_sha256"] = hashlib.sha256(product.encode()).hexdigest()

    def tearDown(self) -> None:
        self.directory.cleanup()

    def test_matching_cache_passes(self) -> None:
        self.assertEqual(check_gsp_tools.check(self.lock, self.cache, "macos-aarch64"), [])

    def test_replaced_missing_and_unpinned_tools_fail(self) -> None:
        (self.cache / "gspc" / "v0.5.0" / "macos-aarch64" / "bin" / "gspc").write_bytes(b"other")
        (self.cache / "sim" / "v1.4.0" / "macos-aarch64" / "bin" / "sim").unlink()
        problems = check_gsp_tools.check(self.lock, self.cache, "macos-aarch64")
        self.assertEqual(len(problems), 2)
        self.assertIn("gspc 0.5.0:", problems[0])
        self.assertIn("pinned", problems[0])
        self.assertIn("python -m gsp.manager install 1.4.0 sim", problems[1])
        self.assertIn("no pin for host linux-x86_64",
                      check_gsp_tools.check(self.lock, self.cache, "linux-x86_64")[0])

    def test_locate_returns_only_a_pinned_binary(self) -> None:
        binary, problems = check_gsp_tools.locate(self.lock, "gspc", self.cache, "macos-aarch64")
        self.assertEqual(problems, [])
        self.assertEqual(binary, self.cache / "gspc" / "v0.5.0" / "macos-aarch64" / "bin" / "gspc")
        (self.cache / "sim" / "v1.4.0" / "macos-aarch64" / "bin" / "sim").write_bytes(b"other")
        binary, problems = check_gsp_tools.locate(self.lock, "sim", self.cache, "macos-aarch64")
        self.assertIsNone(binary)
        self.assertIn("pinned", problems[0])
        binary, problems = check_gsp_tools.locate(self.lock, "gspc", self.cache / "empty",
                                                  "macos-aarch64")
        self.assertIsNone(binary)
        self.assertIn("python -m gsp.manager install 0.5.0 gspc", problems[0])
        self.assertIn("not pinned", check_gsp_tools.locate(self.lock, "other", self.cache)[1][0])

    def test_locate_asks_the_manager_and_never_downloads(self) -> None:
        pinned = self.cache / "gspc" / "v0.5.0" / "macos-aarch64" / "bin" / "gspc"
        calls = []

        def cached(product: str, version: str):
            calls.append((product, version))
            return pinned if product == "gspc" else None

        with mock.patch.object(check_gsp_tools, "manager_cached", cached):
            self.assertEqual(check_gsp_tools.locate(self.lock, "gspc", host="macos-aarch64"),
                             (pinned, []))
            binary, problems = check_gsp_tools.locate(self.lock, "sim", host="macos-aarch64")
        self.assertEqual(calls, [("gspc", "0.5.0"), ("sim", "1.4.0")])
        self.assertIsNone(binary)
        self.assertIn("python -m gsp.manager install 1.4.0 sim", problems[0])

    def test_repository_lock_pins_the_planned_releases(self) -> None:
        lock = json.loads(LOCK.read_text(encoding="utf-8"))
        self.assertEqual({name: entry["version"] for name, entry in lock["tools"].items()},
                         {"gspc": "0.7.0", "sim": "1.6.0"})
        for entry in lock["tools"].values():
            for pinned in entry["hosts"].values():
                self.assertRegex(pinned["binary_sha256"], r"^[0-9a-f]{64}$")


if __name__ == "__main__":
    unittest.main()
