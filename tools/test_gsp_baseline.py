#!/usr/bin/env python3
"""Baseline rewrites must disclose their reason and actual source."""

from __future__ import annotations

import contextlib
from datetime import datetime
import importlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

import gsp_baseline
import gsp_chrome_gate as chrome


class GspBaselineTests(unittest.TestCase):
    def test_cli_refuses_missing_or_blank_reason_before_simulator(self) -> None:
        for name in ("chrome", "surface", "voice", "panel"):
            gate = importlib.import_module(f"gsp_{name}_gate")
            for arguments in (["--write-baseline"], ["--write-baseline", "--reason", "  "],
                              ["--reason", "why"],
                              ["--write-baseline", "--reason", "why", "--quick"]):
                with self.subTest(gate=name, arguments=arguments), \
                     contextlib.redirect_stderr(io.StringIO()), \
                     mock.patch.object(gate.simrun, "pinned_tools") as tools:
                    with self.assertRaises(SystemExit) as error:
                        gate.main(arguments)
                    self.assertEqual(2, error.exception.code)
                    tools.assert_not_called()

    def test_motion_cannot_silently_ignore_baseline_write(self) -> None:
        for name in ("chrome", "surface", "voice"):
            gate = importlib.import_module(f"gsp_{name}_gate")
            with self.subTest(gate=name), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    gate.main(["--write-baseline", "--reason", "why", "--motion", "/tmp/motion"])
                self.assertEqual(2, error.exception.code)

    def test_writer_records_reason_head_date_and_regression_source(self) -> None:
        with tempfile.TemporaryDirectory(prefix="gsp-baseline-") as directory:
            root = Path(directory)
            subprocess.run(["git", "init", "--quiet", str(root)], check=True)
            subprocess.run(["git", "-C", str(root), "-c", "user.name=Test",
                            "-c", "user.email=test@example.invalid", "commit", "--quiet",
                            "--allow-empty", "-m", "test"], check=True)
            head = subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"],
                                           text=True).strip()
            (root / "sample.rgb565").write_bytes(b"frame bytes")
            baseline = root / "baseline.json"
            with mock.patch.object(chrome, "ROOT", root):
                chrome.write_baseline([chrome.State("sample", 0, {})], root, baseline,
                                      reason=" Reviewed new scene input ")
            result = json.loads(baseline.read_text())
            source = result["provenance"]
            self.assertEqual("Reviewed new scene input", source["reason"])
            self.assertEqual(head, source["head"])
            self.assertTrue(source["worktree_dirty"])
            self.assertIsNotNone(datetime.fromisoformat(source["recorded_at_utc"]).tzinfo)
            self.assertEqual(gsp_baseline.SOURCE, source["source"])
            self.assertIn("does not establish LVGL parity", result["note"])
            self.assertEqual(1, result["states"])
            self.assertEqual(chrome.frame_digest(root / "sample.rgb565"),
                             result["frames"]["sample"])

    def test_programmatic_writer_refuses_empty_reason_without_touching_output(self) -> None:
        with tempfile.TemporaryDirectory(prefix="gsp-baseline-") as directory:
            path = Path(directory) / "baseline.json"
            path.write_text("original\n")
            with self.assertRaisesRegex(ValueError, "non-empty reason"):
                chrome.write_baseline([], path.parent, path, reason="  ")
            self.assertEqual("original\n", path.read_text())


if __name__ == "__main__":
    unittest.main(verbosity=2)
