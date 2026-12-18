#!/usr/bin/env python3
"""Verify Home-gesture ordering and product manifest snapshots."""
import hashlib
import tempfile
import unittest
from pathlib import Path

from gsp_runtime_run import EVIDENCE_SEQUENCE, RunError, ordered_evidence, snapshot_product_manifest


class HomeGestureEvidence(unittest.TestCase):
    sequence = EVIDENCE_SEQUENCE[-2:]
    pointer = "19225 pointer 240,348 down\n"
    state = "19264 state: mode 0 style 0, panel closed, boot stage 0\n"
    slide = "19267 home page flow: set page 0 (animated)\n"

    def problems(self, log):
        return ordered_evidence(log, self.sequence)[0]

    def test_state_can_arrive_before_the_tick_requests_the_slide(self):
        self.assertEqual([], self.problems(self.pointer + self.state + self.slide))

    def test_batched_tick_can_report_the_slide_before_state_sampling(self):
        self.assertEqual([], self.problems(self.pointer + self.slide + self.state))

    def test_state_still_has_to_commit_home(self):
        self.assertTrue(self.problems(self.pointer + self.slide))
        self.assertTrue(self.problems(self.pointer + self.slide +
                        "state: mode 1 style 0, panel closed\n"))

    def test_slide_still_has_to_start(self):
        self.assertTrue(self.problems(self.pointer + self.state))

    def test_previous_home_state_cannot_satisfy_the_gesture(self):
        self.assertTrue(self.problems(self.state + self.pointer + self.slide))

    def test_previous_slide_cannot_satisfy_the_gesture(self):
        self.assertTrue(self.problems(self.slide + self.pointer + self.state))

    def test_outcomes_require_the_home_gesture_samples(self):
        self.assertTrue(self.problems(self.state + self.slide))


class ProductManifestEvidence(unittest.TestCase):
    def test_snapshots_preserve_both_versions_without_collecting_build_logs(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            manifest = root / "product.json"
            first = b'{"product":{"version":"1.0.0"}}\n'
            manifest.write_bytes(first)
            digest = hashlib.sha256(first).hexdigest()
            snapshot = snapshot_product_manifest(manifest, root, digest)
            telemetry = root / ".codex-runs"
            telemetry.mkdir()
            (telemetry / "build.log").write_text("build completed", encoding="utf-8")
            self.assertEqual(snapshot, snapshot_product_manifest(manifest, root, digest))

            second = b'{"product":{"version":"1.0.1"}}\n'
            manifest.write_bytes(second)
            newer = snapshot_product_manifest(manifest, root, hashlib.sha256(second).hexdigest())
            self.assertNotEqual(snapshot, newer)
            self.assertEqual(first, snapshot.read_bytes())
            self.assertEqual(second, newer.read_bytes())
            with self.assertRaisesRegex(RunError, "no longer matches"):
                snapshot_product_manifest(manifest, root, digest)

    def test_refuses_to_overwrite_a_changed_snapshot(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            manifest = root / "product.json"
            manifest.write_bytes(b"{}\n")
            digest = hashlib.sha256(manifest.read_bytes()).hexdigest()
            snapshot = snapshot_product_manifest(manifest, root, digest)
            snapshot.write_bytes(b"changed")
            with self.assertRaisesRegex(RunError, "snapshot has changed"):
                snapshot_product_manifest(manifest, root, digest)
            self.assertEqual(b"changed", snapshot.read_bytes())


if __name__ == "__main__":
    unittest.main()
