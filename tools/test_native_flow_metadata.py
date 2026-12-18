"""Native flow deadlines must not weaken the legacy simulator contract."""
import json
from pathlib import Path
import tempfile
import unittest

import validate_product_manifest as manifest


class NativeFlowMetadataTests(unittest.TestCase):
    def validate(self, flow):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / "fixture.v1.json").write_text('{"schema_version":1,"provisioned":true}')
            path = root / "flow.v1.json"
            path.write_text(json.dumps(flow))
            errors = []
            manifest._validate_simulator_test_flow(root, path, "flow", errors)
            return errors

    def flow(self, version):
        return {"schema_version": version, "fixture": "fixture.v1.json",
                "overall_timeout_seconds": 10,
                "steps": [{"id": "home", "command": "home", "expect_log": {"contains": "ready"}}]}

    def test_native_overall_deadline_is_sufficient(self):
        self.assertEqual(self.validate(self.flow(2)), [])

    def test_native_rejects_ignored_step_timeout(self):
        flow = self.flow(2)
        flow["step_timeout_seconds"] = 8
        self.assertTrue(self.validate(flow))

    def test_legacy_still_requires_startup_and_step_deadlines(self):
        errors = self.validate(self.flow(1))
        self.assertTrue(any("startup_timeout_seconds" in e for e in errors))
        self.assertTrue(any("step_timeout_seconds" in e for e in errors))
        flow = self.flow(1)
        flow.update(startup_timeout_seconds=2, step_timeout_seconds=3)
        self.assertEqual(self.validate(flow), [])

    def test_native_still_requires_a_bounded_deadline(self):
        for invalid in (None, True, 0, 121, float("inf")):
            with self.subTest(invalid=invalid):
                flow = self.flow(2)
                flow["overall_timeout_seconds"] = invalid
                self.assertTrue(self.validate(flow))


if __name__ == "__main__":
    unittest.main()
