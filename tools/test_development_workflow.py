#!/usr/bin/env python3
"""Check that test partitioning preserves coverage and failures remain visible."""

import contextlib
import io
import json
from pathlib import Path
import re
import sys
import tempfile
import subprocess
from types import SimpleNamespace
import unittest
from unittest import mock

import check_dev
import run_product_tooling as runner
import install_agent_entrypoints as entrypoints


def iter_test_ids(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from iter_test_ids(item)
        else:
            yield item.id()


def markdown_table(text, header):
    rows = []
    for line in text[text.index(header):].splitlines()[1:]:
        if line.startswith("|"):
            rows.append(line)
        elif rows:
            break
    return "\n".join(rows)


def missing_skill_paths(root: Path, skill: Path) -> list[str]:
    """Check explicit framework paths and skill-relative Markdown links.

    Product-owned paths, shell commands and placeholder/glob paths are not
    framework references. Root directory names identify the owned references.
    """
    text = skill.read_text(encoding="utf-8")
    references = re.findall(
        r"`((?:\.agents/|\.claude/|skills/|docs/|tools/|cmake/|components/|examples/|design/)"
        r"[\w./-]*)`", text)
    candidates = [(reference, root / reference) for reference in references]
    for reference in re.findall(r"\]\(([^)\s]+)\)", text):
        reference = reference.split("#", 1)[0]
        if reference and not re.match(r"[a-zA-Z][a-zA-Z0-9+.-]*:", reference):
            candidates.append((reference, skill.parent / reference))
    return sorted({reference for reference, path in candidates if not path.exists()})


class DevelopmentWorkflowTests(unittest.TestCase):
    def test_small_file_selection_does_not_expand_to_unrelated_gates(self):
        self.assertEqual("^(development_workflow)$", check_dev.checks_for_files([
            "docs/DEVELOPMENT.md", "tools/check_dev.py"]))
        self.assertEqual("^(ui_gsp_panel_quick)$", check_dev.checks_for_files([
            "components/mosaico_core/src/gsp/mosaico_ui_gsp_panel.c"]))
        self.assertEqual("^(agent_entrypoints|development_workflow)$",
            check_dev.checks_for_files(["tools/install_agent_entrypoints.py"]))
        self.assertEqual("^(runtime_time_wrap)$", check_dev.checks_for_files([
            "components/mosaico_core/private/mosaico_time.h", "sim/test_time.c"]))
        self.assertEqual("^(product_runtime_boundary|runtime_time_wrap)$",
            check_dev.checks_for_files([
                "components/mosaico_core/src/mosaico_runtime_product.c"]))
        self.assertEqual("^(idf_low_noise_build)$", check_dev.checks_for_files([
            "skills/idf-low-noise-build/scripts/idf_low_noise_build.py"]))
        self.assertEqual("^(ui_gsp_surface_quick)$", check_dev.checks_for_files([
            "components/mosaico_core/ui/fragments/boot.json", "sim/gsp/surface_gate.c"]))
        for paths in (["components/new_owner/file.c"], ["../outside.c"], []):
            with self.assertRaises(ValueError):
                check_dev.checks_for_files(paths)

    def test_implicit_full_run_is_rejected_before_any_execution(self):
        for arguments in ([], ["--sim"], ["--files", "unknown.c"],
                          ["--files", "AGENTS.md", "--all"]):
            with mock.patch.object(sys, "argv", ["check_dev.py", *arguments]), \
                 mock.patch.object(check_dev, "run_step") as run, \
                 contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                check_dev.main()
            self.assertEqual(error.exception.code, 2)
            run.assert_not_called()

    def test_file_plan_is_read_only_and_requires_no_skips(self):
        output = io.StringIO()
        with mock.patch.object(sys, "argv", ["check_dev.py", "--files", "AGENTS.md", "--list"]), \
             mock.patch.object(check_dev, "run_step") as run, contextlib.redirect_stdout(output):
            self.assertEqual(check_dev.main(), 0)
        run.assert_not_called()
        self.assertIn("development_workflow", output.getvalue())
        self.assertIn("no-skip:", output.getvalue())
        self.assertNotIn("tooling-fast:", output.getvalue())

    def test_framework_skill_references_exist(self):
        root = Path(__file__).resolve().parents[1]
        skills = sorted([*root.glob(".agents/skills/*/SKILL.md"),
                         *root.glob(".claude/skills/*/SKILL.md"),
                         *root.glob("skills/*/SKILL.md")])
        self.assertGreater(len(skills), 5)
        for skill in skills:
            with self.subTest(skill=skill.relative_to(root)):
                self.assertEqual([], missing_skill_paths(root, skill))

    def test_skill_path_guard_detects_deleted_framework_and_relative_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            skill = root / "skills/example/SKILL.md"
            skill.parent.mkdir(parents=True)
            (skill.parent / "valid.md").write_text("present")
            skill.write_text("Read `design/design-contract/app.manifest.json`, "
                             "[missing](references/missing.md), [valid](valid.md), "
                             "and [web](https://example.com/docs). "
                             "Product inputs `fonts/font_manifest.json` and "
                             "`tools/<product>.py` are not framework paths.")
            self.assertEqual(["design/design-contract/app.manifest.json",
                              "references/missing.md"], missing_skill_paths(root, skill))

    def test_routing_and_change_map_paths_exist(self):
        # Agents act on these tables directly; a renamed file must fail here
        # rather than send the next task to a path that is gone. Change-map
        # entries may be written relative to components/ or a component.
        root = Path(__file__).resolve().parents[1]
        bases = [root, root / "components",
                 *sorted(p for p in (root / "components").iterdir() if p.is_dir())]
        path = re.compile(r"`([\w.-]+(?:/[\w.-]+)+\."
                          r"(?:c|h|py|md|html|json|mjs|sh|cmake|yml))`")
        agents = (root / "AGENTS.md").read_text(encoding="utf-8")
        development = (root / "docs" / "DEVELOPMENT.md").read_text(encoding="utf-8")
        referenced = set(path.findall(markdown_table(agents, "| Task |")))
        referenced |= set(path.findall(markdown_table(development, "| Change |")))
        self.assertGreater(len(referenced), 20)
        missing = sorted(item for item in referenced
                         if not any((base / item).exists() for base in bases))
        self.assertEqual([], missing)

    def test_template_fixture_excludes_caches_but_preserves_authored_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "source"
            destination = Path(directory) / "fixture"
            authored = ("main/app.c", "assets/building.bin", ".cursor/rules/workflow.mdc")
            generated = ("build/cache.bin", "build-any/cache.bin",
                         "managed_components/vendor/file.c", ".codex-runs/log",
                         "__pycache__/stale.pyc", "sdkconfig")
            for name in (*authored, *generated):
                path = source / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(name)
            runner.tooling.copy_template_fixture(source, destination)
            files = {path.relative_to(destination).as_posix()
                     for path in destination.rglob("*") if path.is_file()}
            self.assertEqual(set(authored), files)

    def test_pending_notes_are_allowed_only_in_explicit_development_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner.tooling.copy_release_metadata(root)
            changelog = root / "CHANGELOG.md"
            changelog.write_text(changelog.read_text().replace(
                "## Unreleased\n", "## Unreleased\n\n- Pending behavior.\n", 1))
            verify = runner.tooling.verify_release_metadata
            self.assertEqual(runner.tooling.ROOT_RELEASE_VERSION, verify(root, development=True))
            for options in ({}, {"release_gate": True}, {"development": True, "release_gate": True}):
                with self.assertRaises(runner.tooling.ReleaseMetadataError):
                    verify(root, **options)
            readme = root / "README.md"
            readme.write_text(readme.read_text().replace(
                f"firmware v{runner.tooling.ROOT_RELEASE_VERSION}", "firmware v99.0.0", 1))
            with self.assertRaisesRegex(runner.tooling.ReleaseMetadataError, "metadata differs"):
                verify(root, development=True)

    def test_target_selection_works_before_test_binaries_exist(self):
        selected = {"tests": [{"name": "clock"}, {"name": "python_check"}]}
        catalog = {"clock": "clock_test", "unrelated": "other_test"}
        self.assertEqual(["clock_test"], check_dev.selected_targets(catalog, selected))
        with self.assertRaisesRegex(ValueError, "No fast tests"):
            check_dev.selected_targets(catalog, {"tests": []})
        with self.assertRaisesRegex(ValueError, "missing.*qr_parity"):
            check_dev.selected_targets(catalog, selected, ["sim/test_qr.c"])

    def test_strict_ctest_report_rejects_skips_and_incomplete_evidence(self):
        # CTest normally exits zero for SKIP_RETURN_CODE=77. Its JUnit status
        # and skipped child preserve the distinction from an executed test.
        reports = {
            "pass": '<testsuite tests="1" skipped="0"><testcase name="clock" status="run"/></testsuite>',
            "skip": '<testsuite tests="1" skipped="1"><testcase name="clock" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase></testsuite>',
            "disabled": '<testsuite tests="1" disabled="1"><testcase name="clock" status="run"/></testsuite>',
            "failed": '<testsuite tests="1"><testcase name="clock" status="run"><failure/></testcase></testsuite>',
            "nested_skip": '<testsuite tests="1"><testcase name="clock" status="run"><system-out>Ran 4 tests\n\nOK (skipped=1)\n</system-out></testcase></testsuite>',
            "empty": '<testsuite tests="0"/>',
            "omitted": '<testsuite tests="1"><testcase name="other" status="run"/></testsuite>',
            "count": '<testsuite tests="2"><testcase name="clock" status="run"/></testsuite>',
            "malformed": '<testsuite',
        }
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            report = root / "ctest.xml"
            log = root / "no-skip.log"
            for name, contents in reports.items():
                with self.subTest(name=name), contextlib.redirect_stdout(io.StringIO()):
                    report.write_text(contents)
                    result = check_dev.check_no_skipped_tests(report, ["clock"], log)
                    self.assertEqual(result["exit_code"], 0 if name == "pass" else 2)
                    self.assertTrue(log.read_text())
            report.unlink()
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(check_dev.check_no_skipped_tests(
                    report, ["clock"], log)["exit_code"], 2)

    def test_strict_simulator_records_skipped_test_as_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build = root / "sim/build"
            build.mkdir(parents=True)
            (build / "mosaico-test-targets.json").write_text("{}")

            def run(command, log, **options):
                log.write_text(('{"tests": [{"name": "ui"}]}')
                               if log.stem == "select-tests" else "OK\n")
                if log.stem == "ctest-fast":
                    report = Path(command[command.index("--output-junit") + 1])
                    report.write_text('<testsuite tests="1" skipped="1">'
                                      '<testcase name="ui" status="notrun"><skipped/></testcase>'
                                      '</testsuite>')
                return {"command": command, "exit_code": 0, "seconds": 0.01, "log": str(log)}

            with mock.patch.object(check_dev, "ROOT", root), \
                 mock.patch.object(sys, "argv", ["check_dev.py", "--sim", "--all", "--no-skip"]), \
                 mock.patch.object(check_dev, "run_step", side_effect=run), \
                 contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(check_dev.main(), 1)
            summaries = list((root / ".codex-runs/development").glob("*/result.json"))
            summary = json.loads(summaries[0].read_text())
            self.assertTrue(summary["no_skip"])
            self.assertEqual(summary["exit_code"], 2)
            self.assertEqual(Path(summary["steps"][-1]["log"]).stem, "no-skip")

    def test_warm_simulator_uses_regeneration_instead_of_full_configure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build = root / "sim/build"
            build.mkdir(parents=True)
            (build / "mosaico-test-targets.json").write_text("{}")
            (build / "CMakeCache.txt").write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={root / 'sim'}\n")
            args = SimpleNamespace(build_dir="sim/build", reconfigure=False,
                                   config=None, jobs=2, tests="clock")
            with mock.patch.object(check_dev, "ROOT", root):
                _, setup, _, select = check_dev.simulator_plan(args)
                self.assertEqual("refresh-catalog", setup[0])
                self.assertIn("mosaico_test_catalog", setup[1])
                self.assertEqual(["-R", "clock"], select[-2:])
                args.reconfigure = True
                self.assertEqual("configure", check_dev.simulator_plan(args)[1][0])
                args.reconfigure = False
                with (build / "CMakeCache.txt").open("a") as stream:
                    stream.write("Python3_EXECUTABLE:FILEPATH=/old/venv/bin/python\n")
                _, setup, _, _ = check_dev.simulator_plan(args)
                self.assertEqual("configure", setup[0])
                self.assertIn(f"-DPython3_EXECUTABLE={sys.executable}", setup[1])

    def test_entrypoint_refresh_preserves_user_text_and_is_idempotent(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "AGENTS.md"
            path.write_text("# User rules\n\n" + entrypoints.POINTER_MARK +
                            "\n## Mosaico IDEA SDK\n\n" +
                            "**Read `/old/docs/FIELD-NOTES.md` before writing product code** — it carries\n" +
                            "the traps no gate enforces. Policy and delivery rules: `/old/AGENTS.md`.\n\n" +
                            "## User appendix\nKeep this.\n")
            entrypoints.install_agents_md(root)
            first = path.read_text()
            self.assertTrue(first.startswith("# User rules"))
            self.assertTrue(first.endswith("## User appendix\nKeep this.\n"))
            self.assertEqual(first.count(entrypoints.POINTER_MARK), 1)
            self.assertEqual(first.count(entrypoints.POINTER_END), 1)
            self.assertEqual([], entrypoints.install_agents_md(root))
            self.assertEqual(first, path.read_text())

    def test_timeout_terminates_child_processes_and_records_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            pid_file = root / "child.pid"
            command = [sys.executable, "-c", (
                "import subprocess,sys,time; from pathlib import Path; "
                "child=subprocess.Popen([sys.executable,'-c','import time; time.sleep(60)']); "
                f"Path({str(pid_file)!r}).write_text(str(child.pid)); time.sleep(60)"
            )]
            with contextlib.redirect_stdout(io.StringIO()):
                result = check_dev.run_step(command, root / "timeout.log", timeout=1)
            self.assertEqual(result["exit_code"], 124)
            state = subprocess.run(["ps", "-o", "stat=", "-p", pid_file.read_text()],
                                   text=True, capture_output=True).stdout.strip()
            self.assertTrue(not state or state.startswith("Z"), state)

    def test_partitions_cover_every_original_test_once(self):
        expected = set(iter_test_ids(unittest.defaultTestLoader.loadTestsFromModule(runner.tooling)))
        selected = [name for group in runner.SUITES for name in iter_test_ids(runner.load_suite(group))]
        self.assertEqual(len(selected), len(set(selected)))
        self.assertEqual(expected, set(selected))
        self.assertEqual(expected, set(iter_test_ids(runner.load_suite("all"))))

    def test_new_test_class_requires_explicit_classification(self):
        added = type("NewTests", (unittest.TestCase,), {"__module__": runner.tooling.__name__})
        with mock.patch.object(runner.tooling, "NewTests", added, create=True):
            with self.assertRaisesRegex(ValueError, "unassigned=.*NewTests"):
                runner.load_suite("fast")

    def test_failed_command_keeps_full_log_and_bounded_diagnostics(self):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory) / "failed.log"
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                result = check_dev.run_step([
                    sys.executable, "-c",
                    "import sys; print('detail\\n' * 100); sys.exit(7)",
                ], log)
            self.assertEqual(result["exit_code"], 7)
            self.assertEqual(log.read_text().count("detail"), 100)
            self.assertLessEqual(len(output.getvalue().splitlines()), 31)
            self.assertIn("FAIL", output.getvalue())

    def test_missing_executable_is_a_failed_step(self):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory) / "missing.log"
            with contextlib.redirect_stdout(io.StringIO()):
                result = check_dev.run_step([str(Path(directory) / "missing")], log)
            self.assertEqual(result["exit_code"], 127)
            self.assertTrue(log.read_text())

    def test_cli_stops_after_failure_and_records_failed_summary(self):
        failure = {"exit_code": 7, "seconds": 0.01, "log": "failed.log"}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with mock.patch.object(check_dev, "ROOT", root), \
                 mock.patch.object(sys, "argv", ["check_dev.py", "--all"]), \
                 mock.patch.object(check_dev, "run_step", return_value=failure) as run, \
                 contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(check_dev.main(), 1)
            self.assertEqual(run.call_count, 1)
            summaries = list((root / ".codex-runs/development").glob("*/result.json"))
            self.assertEqual(len(summaries), 1)
            summary = json.loads(summaries[0].read_text())
            self.assertEqual(summary["exit_code"], 7)
            self.assertEqual(len(summary["steps"]), 1)

    def test_retention_only_selects_old_completed_automatic_runs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stale = set()
            for outcome in (0, 1):
                for index in range(7):
                    run = root / f"20261126-1{outcome}{index:02d}00-run"
                    run.mkdir()
                    (run / "result.json").write_text(json.dumps({
                        "scope": "sim", "exit_code": outcome, "steps": [],
                    }))
                    if index < 2:
                        stale.add(run)
            (root / "20260908-012345-active").mkdir()
            (root / "20260908-012345-broken").mkdir()
            (root / "20260908-012345-broken" / "result.json").write_text("{")
            (root / "20260908-012345-link").symlink_to(min(stale))
            (root / "manual-capture").mkdir()
            self.assertEqual(stale, set(check_dev.retired_run_dirs(root)))

    def test_history_is_read_only_and_distinguishes_failed_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result = root / ".codex-runs/development/20260908-example/result.json"
            result.parent.mkdir(parents=True)
            result.write_text(json.dumps({"exit_code": 7, "seconds": 12.5,
                                          "scope": "sim", "steps": []}))
            fixture = root / ".codex-runs/development/fixture-not-a-run/result.json"
            fixture.parent.mkdir(parents=True)
            fixture.write_text("{}")
            before = set(root.rglob("*"))
            output = io.StringIO()
            with mock.patch.object(check_dev, "ROOT", root), \
                 mock.patch.object(sys, "argv", ["check_dev.py", "--last"]), \
                 mock.patch.object(check_dev, "run_step") as run, \
                 contextlib.redirect_stdout(output):
                self.assertEqual(check_dev.main(), 0)
            run.assert_not_called()
            self.assertEqual(set(root.rglob("*")), before)
            self.assertIn("exit=7", output.getvalue())
            self.assertIn("No checks executed", output.getvalue())
            for invalid in (["--last", "0"], ["--last", "--sim"], ["--tests", "clock"],
                            ["--no-skip"], ["--last", "--no-skip"]):
                with mock.patch.object(sys, "argv", ["check_dev.py", *invalid]), \
                     contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    check_dev.main()


if __name__ == "__main__":
    unittest.main()
