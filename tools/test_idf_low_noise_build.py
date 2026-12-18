#!/usr/bin/env python3
"""Host-only tests for the repository IDF low-noise build runner."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
RUNNER_PATH = (
    ROOT
    / "skills"
    / "idf-low-noise-build"
    / "scripts"
    / "idf_low_noise_build.py"
)
SPEC = importlib.util.spec_from_file_location("idf_low_noise_build", RUNNER_PATH)
assert SPEC is not None and SPEC.loader is not None
runner = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = runner
SPEC.loader.exec_module(runner)


class LowNoiseBuildTests(unittest.TestCase):
    def test_default_build_reuses_project_build_directory(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory).resolve()
            build_dir, defines = runner.resolve_build_options(
                project, None, ["FOO=bar"]
            )

        self.assertEqual(project / "build", build_dir)
        self.assertEqual(
            ["FOO=bar"], defines
        )

    def test_explicit_build_dir_and_defines_are_passed_through(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory).resolve()
            build_dir, defines = runner.resolve_build_options(
                project,
                Path("../outside-build"),
                ["IDF_TARGET=esp32s31", "FEATURE=x=y"],
            )

        self.assertEqual(project.parent / "outside-build", build_dir)
        self.assertEqual(["IDF_TARGET=esp32s31", "FEATURE=x=y"], defines)

    def test_retention_preserves_failures_and_nonstandard_runs(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory)
            root = runner.default_log_root(project)

            def run(i, **fields):
                path = root / f"20261214-1100{i:02}-build-123"
                path.mkdir(parents=True)
                for name in ("command.json", "raw.log", "clean.log"):
                    (path / name).touch()
                runner.write_json(path / "result.json", {
                    "run_id": path.name, "action": "build", "project": str(project),
                    "status": "ok", "exit_code": 0, **fields,
                })
                return path

            failed = run(1, status="failed", exit_code=1)
            manual = run(2)
            (manual / "measurements.csv").touch()
            other = run(3, project="other")
            active = run(4)
            (active / "result.json").unlink()
            linked = run(5)
            (linked / "raw.log").unlink()
            (linked / "raw.log").symlink_to(failed / "raw.log")
            builds = [run(i + 6) for i in range(runner.BUILD_HISTORY + 1)]
            runner.prune_success_logs(project, root, builds[-1].name)
            self.assertFalse(builds[0].exists())
            self.assertEqual(set(root.iterdir()), {failed, manual, other, active, linked, *builds[1:]})
            self.assertTrue((failed / "raw.log").is_file())

    def test_mosaico_defaults_supply_configured_target(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory)
            (project / "sdkconfig.mosaico.defaults").write_text(
                'CONFIG_IDF_TARGET="esp32s31"\n', encoding="utf-8"
            )

            target = runner.configured_target(project, project / "build")

        self.assertEqual("esp32s31", target)

    def test_relative_project_description_artifacts_use_build_directory(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            build_dir = Path(directory) / "build-application"
            build_dir.mkdir()
            (build_dir / "app.bin").write_bytes(b"binary")
            (build_dir / "project_description.json").write_text(
                json.dumps({"app_bin": "app.bin"}), encoding="utf-8"
            )

            artifacts = runner.collect_artifacts(build_dir)

        self.assertEqual(1, len(artifacts))
        self.assertEqual(
            str((build_dir / "app.bin").resolve()), artifacts[0]["path"]
        )

    def test_full_log_is_retained_while_stdout_stays_bounded(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            project = root / "project"
            build_dir = project / "build"
            log_root = project / ".codex-runs" / "idf-low-noise-build"
            build_dir.mkdir(parents=True)
            (build_dir / "app.bin").write_bytes(b"binary")
            output = io.StringIO()
            command = [
                sys.executable,
                "-c",
                "print('compile line\\n' * 300); print('warning: retained')",
            ]
            with mock.patch.object(
                runner, "idf_command", return_value=command
            ), contextlib.redirect_stdout(output):
                result = runner.run_build_step(
                    action="build",
                    project=project,
                    idf_path=root,
                    arguments=[
                        "-B",
                        str(build_dir),
                        "-D",
                        "FEATURE=enabled",
                        "build",
                    ],
                    log_root=log_root,
                    build_dir=build_dir,
                    defines=["FEATURE=enabled"],
                )

            run_id = (log_root / "latest.txt").read_text(encoding="utf-8").strip()
            raw = (log_root / run_id / "raw.log").read_text(encoding="utf-8")
            metadata = json.loads(
                (log_root / run_id / "result.json").read_text(encoding="utf-8")
            )

        self.assertEqual(0, result)
        self.assertGreater(len(raw.splitlines()), 250)
        self.assertLess(len(output.getvalue().splitlines()), 20)
        self.assertEqual(str(build_dir), metadata["build_dir"])
        self.assertEqual(
            ["FEATURE=enabled"], metadata["defines"]
        )
        self.assertEqual(str((build_dir / "app.bin").resolve()),
                         metadata["artifacts"][0]["path"])

    def test_failed_build_bounds_long_ninja_lines_and_does_not_advertise_stale_binary(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "app.bin").write_bytes(b"old binary")
            output = io.StringIO()
            command = [sys.executable, "-c",
                       "print('CMake Error: missing component'); "
                       "print(('FAILED: ' + 'long/path/' * 5000 + '\\n') * 25); exit(2)"]
            with mock.patch.object(runner, "idf_command", return_value=command), \
                 contextlib.redirect_stdout(output):
                code = runner.run_build_step(action="build", project=root, idf_path=root,
                    arguments=[], log_root=root / "logs", build_dir=root, defines=[])
            run_id = (root / "logs/latest.txt").read_text().strip()
            raw = (root / "logs" / run_id / "raw.log").read_text()
        text = output.getvalue()
        self.assertEqual(code, 2)
        self.assertIn("missing component", text)
        self.assertIn("truncated", text)
        self.assertNotIn("artifact:", text)
        self.assertLess(len(text), runner.DEFAULT_MAX_CHARS + 1500)
        self.assertLessEqual(max(map(len, text.splitlines())), runner.DEFAULT_MAX_LINE_CHARS)
        self.assertGreater(len(raw), 1_000_000)

    def test_inspect_bounds_grep_and_tail_but_full_is_explicit(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            raw = ("FAILED: " + "path/" * 2000 + "\n") * 150
            (root / "clean.log").write_text(raw)
            for grep, tail, full in (("FAILED", None, False), (None, 150, False),
                                     (None, 0, False), (None, None, True)):
                output = io.StringIO()
                with self.subTest(grep=grep, tail=tail, full=full), \
                     contextlib.redirect_stdout(output):
                    code = runner.inspect_log(root, grep_pattern=grep, context=4,
                                              tail=tail, full=full)
                    self.assertEqual(code, 0)
                    if full:
                        self.assertIn(raw, output.getvalue())
                    else:
                        self.assertLess(len(output.getvalue()), runner.DEFAULT_MAX_CHARS + 500)
                        if tail == 0:
                            self.assertNotIn("FAILED", output.getvalue())


if __name__ == "__main__":
    unittest.main()
