#!/usr/bin/env python3
"""Run development checks with retained logs and a short timing summary."""

from __future__ import annotations

import argparse
from fnmatch import fnmatchcase
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
RUN_HISTORY_LIMIT = 5
RUN_DIR_NAME = re.compile(r"[0-9]{8}-[0-9]{6}-[a-z0-9_]+")

# Explicit ownership routes, not a dependency graph or permission to skip checks.
# Unknown paths require a deliberate --sim --tests selection instead of silently
# expanding a small edit into every test, firmware build and historical replay.
FILE_CHECKS = (
    (("tools/verify_release_metadata.py", "tools/test_release_metadata_tags.py"),
     ("release_metadata_tags",)),
    (("components/mosaico_core/include/mosaico_scheduler.h",
      "components/mosaico_core/include/mosaico_reminders.h",
      "components/mosaico_core/include/mosaico_countdown.h",
      "components/mosaico_core/private/mosaico_scheduler_internal.h",
      "components/mosaico_core/src/mosaico_runtime_scheduler.c",
      "components/mosaico_core/src/mosaico_reminders.c",
      "components/mosaico_core/src/mosaico_countdown.c",
      "components/mosaico_board/src/board_schedule_mcp.c",
      "sim/test_system_scheduler.c", "sim/test_reminder_model.c", "tools/test_system_mcp.py"),
     ("system_scheduler", "system_scheduler_mcp", "reminder_model")),
    (("tools/test_wake_endpoint.py", "components/mosaico_wake/src/mosaico_wake.c",
      "components/mosaico_wake/Kconfig"), ("wake_endpoint_owner",)),
    (("tools/test_wake_followup_idle.py", "components/mosaico_wake/src/mosaico_wake_followup.c",
      "components/mosaico_wake/include/mosaico_wake.h"),
     ("wake_followup_idle_owner", "wake_followup_gate", "board_voice_manual_turn")),
    ((".rgignore", "AGENTS.md", "CLAUDE.md", "README.md", "CHANGELOG.md", "docs/*.md",
      ".agents/*", ".claude/*", ".cursor/*"), ("development_workflow",)),
    (("tools/check_dev.py", "tools/test_development_workflow.py", ".gitlab-ci.yml",
      ".github/workflows/*", "tools/ci/*"), ("development_workflow",)),
    (("components/mosaico_fonts/include/mosaico_gfb_reader.h",
      "components/mosaico_fonts/src/mosaico_gfb_reader.c",
      "sim/test_gfb_reader.c"), ("gfb_reader",)),
    (("components/mosaico_fonts/include/mosaico_otf_cache.h",
      "components/mosaico_fonts/src/mosaico_otf_cache.c",
      "sim/test_otf_cache.c"), ("otf_cache",)),
    (("components/mosaico_jpeg/*", "sim/test_jpeg_enc.c",
      "tools/test_jpeg_enc.py"), ("jpeg_enc",)),
    (("components/mosaico_core/include/mosaico_json.h",
      "sim/test_json.c"), ("json_helpers",)),
    (("cmake/mosaico_web_assets.cmake", "tools/mosaico_compress_asset.py",
      "tools/test_compress_asset.py"), ("development_workflow",)),
    (("tools/install_agent_entrypoints.py", "tools/test_agent_entrypoints.py"),
     ("agent_entrypoints", "development_workflow")),
    (("skills/idf-low-noise-build/*", "tools/test_idf_low_noise_build.py"),
     ("idf_low_noise_build",)),
    (("sim/test_qr.c",), ("qr_parity",)),
    (("sim/test_text_layout.c",), ("text_layout_parity",)),
    (("tools/test_gsp_fonts.py", "tools/testdata/gsp_fonts/*"),
     ("gsp_font_tools",)),
    (("components/mosaico_core/include/mosaico_runtime.h",
      "components/mosaico_core/private/mosaico_runtime_internal.h",
      "components/mosaico_core/private/mosaico_runtime_namespace.h",
      "components/mosaico_core/src/mosaico_runtime.c",
      "components/mosaico_core/src/mosaico_runtime_init.c",
      "components/mosaico_core/src/mosaico_runtime_content_motion.c"),
     ("runtime_core_behavior", "runtime_key_interaction", "gsp_runtime_entry_lifecycle")),
    (("sim/test_runtime_core.c",), ("runtime_core_behavior",)),
    (("sim/test_gsp_runtime_entry.c",), ("gsp_runtime_entry_lifecycle",)),
    (("sim/test_runtime_keys.c",), ("runtime_key_interaction",)),
    (("sim/runtime_input_test/mosaico_runtime_internal.h",),
     ("runtime_gesture_interaction", "runtime_key_interaction")),
    (("sim/gsp/runtime_*.script", "sim/gsp/runtime_pc_hooks.c", "sim/gsp/runtime_driver.c"),
     ("gsp_runtime_evidence_contract", "gsp_runtime_entry_lifecycle")),
    (("components/mosaico_core/private/mosaico_ui.h",
      "components/mosaico_core/src/gsp/mosaico_ui_gsp.h",
      "components/mosaico_core/src/gsp/mosaico_ui_gsp_root.c"),
     ("gsp_scene_link", "ui_gsp_surface_quick", "ui_gsp_chrome_quick")),
    (("components/mosaico_core/private/mosaico_time.h", "sim/test_time.c"),
     ("runtime_time_wrap",)),
    (("components/mosaico_core/src/mosaico_runtime_product.c",),
     ("runtime_time_wrap", "product_runtime_boundary")),
    (("components/mosaico_core/src/mosaico_runtime_chrome.c",
      "components/mosaico_core/src/gsp/mosaico_ui_gsp_chrome.c",
      "components/mosaico_core/ui/fragments/hud.json",
      "components/mosaico_core/ui/fragments/pairing.json",
      "components/mosaico_core/ui/fragments/charging.json",
      "sim/gsp/chrome_gate.c", "parity/chrome_baseline.json", "tools/gsp_chrome_gate.py"),
     ("ui_gsp_chrome_quick",)),
    (("components/mosaico_core/src/mosaico_runtime_panel.c",
      "components/mosaico_core/src/gsp/mosaico_ui_gsp_panel.c",
      "components/mosaico_core/ui/fragments/panel.json",
      "sim/gsp/panel_gate.c", "parity/panel_baseline.json", "tools/gsp_panel_gate.py"),
     ("ui_gsp_panel_quick",)),
    (("components/mosaico_core/optional/mosaico_onboarding_ui/mosaico_runtime_guide.c",
      "components/mosaico_core/optional/mosaico_wifi_setup_ui/mosaico_runtime_wifi_setup.c",
      "components/mosaico_core/src/mosaico_runtime_setup.c",
      "components/mosaico_core/optional/mosaico_onboarding_ui/mosaico_ui_gsp_guide.c",
      "components/mosaico_core/optional/mosaico_wifi_setup_ui/mosaico_ui_gsp_boot.c",
      "components/mosaico_core/src/gsp/mosaico_ui_gsp_status.c",
      "components/mosaico_core/ui/fragments/guide.json",
      "components/mosaico_core/ui/fragments/status.json",
      "components/mosaico_core/ui/fragments/boot.json",
      "sim/gsp/surface_gate.c", "parity/surface_baseline.json", "tools/gsp_surface_gate.py"),
     ("ui_gsp_surface_quick",)),
    (("components/mosaico_core/src/mosaico_runtime_voice.c",
      "components/mosaico_core/src/gsp/mosaico_ui_gsp_voice.c",
      "components/mosaico_core/private/mosaico_runtime_voice.h",
      "components/mosaico_core/ui/fragments/activation.json",
      "components/mosaico_core/ui/fragments/voice.json",
      "sim/gsp/voice_gate.c", "parity/voice_baseline.json", "tools/gsp_voice_gate.py"),
     ("ui_gsp_voice_quick",)),
    (("components/mosaico_core/src/mosaico_runtime_gesture.c",
      "components/mosaico_core/src/mosaico_runtime_keys.c",
      "components/mosaico_core/private/mosaico_interaction.h",
      "components/mosaico_core/include/mosaico_spec.h"),
     ("runtime_gesture_interaction", "runtime_key_interaction", "interaction_policy")),
    (("components/mosaico_core/src/mosaico_state_blob.c",
      "components/mosaico_core/include/mosaico_state_store.h",
      "components/mosaico_board/src/board_store.c",
      "components/mosaico_board/src/board_vibe_shared.c",
      "sim/test_board_store.c", "sim/test_state_store.c"),
     ("board_product_store_reboot", "state_store_codec")),
    (("components/mosaico_board/src/board_network*.c",
      "components/mosaico_board/src/board_station_change.c",
      "components/mosaico_board/src/board_prov_*.c",
      "sim/test_network_owner.c", "sim/test_station_change.c"),
     ("network_owner", "station_change", "provisioning_codec", "captive_dns_reply")),
    (("components/mosaico_board/src/board_voice*.c",
      "sim/test_board_voice*.c"),
     ("board_voice_manual_turn", "board_voice_conversation",
      "board_voice_playback_ownership", "board_voice_wake_admission")),
    (("components/mosaico_board/src/board_audio*.c",
      "components/mosaico_board/src/board_product_audio.c",
      "components/mosaico_board/src/board_microphone_features.c"),
     ("board_audio_output_gate", "board_audio_playback_epoch",
      "board_audio_playback_tail", "board_audio_volume_mailbox",
      "product_audio_admission", "product_audio_cleanup",
      "microphone_feature_extraction")),
    (("components/mosaico_board/src/board_subboard.c",
      "components/mosaico_board/src/board_product_validate.c",
      "components/mosaico_board/src/board_supply.c",
      "components/mosaico_board/src/board_haptic.c",
      "components/mosaico_board/src/board_power.c",
      "components/mosaico_board/src/mosaico_hw_hooks.c",
      "components/mosaico_board/private/board_internal.h",
      "components/mosaico_board/CMakeLists.txt",
      "components/mosaico_board/mosaico_board_sources.cmake"),
     ("board_product_store_reboot", "board_product_sim_services",
      "board_subboard_services", "charge_trend_filter")),
    (("components/mosaico_voice/*", "sim/test_voice_*.c",
      "tools/test_voice_lifecycle.py", "tools/test_realtime_followup_state.py"),
     ("voice_storage_owners", "voice_uplink_owner", "voice_turn_owner",
      "voice_tts_owner", "voice_realtime_owner", "voice_transport_owner",
      "voice_events_owner", "voice_response_owner", "voice_realtime_guard",
      "voice_lifecycle_model", "voice_realtime_followup_state")),
    (("components/mosaico_wake/*", "sim/test_wake_*.c"),
     ("wake_followup_gate", "wake_barge_gate", "wake_echo_correlation",
      "wake_reference_queue", "wake_turn_gate", "wake_sr_alloc", "wake_model_image")),
    (("components/mosaico_iris/*", ".gitmodules", "dependencies.lock",
      "examples/product_template/dependencies.lock", "mosaico.py",
      "tools/mosaico_utils_paths.py", "cmake/mosaico_utils_paths.cmake",
      "cmake/mosaico_driver_guards.cmake", "tools/patch_bq27220_profile_read_guard.py",
      "cmake/mosaico_baseline.cmake", "cmake/mosaico_recovery_image.cmake",
      "cmake/mosaico_system_update.cmake", "cmake/mosaico_wake_model.cmake",
      "tools/prepare_system_update.py", "tools/mosaico_wake_model.py",
      "tools/test_prepare_system_update.py",
      "tools/migrate_to_utils_recovery.py", "tools/verify_iris_source_pin.py",
      "idf_ext.py", "examples/product_template/idf_ext.py"),
     ("iris_source_pin", "iris_ota_health", "iris_ota_deadline",
      "iris_host_compat", "recovery_system_update", "recovery_migration",
      "idf_ext_flash_guard")),
    (("tools/check_product_budget.py", "tools/test_product_budget.py"), ("product_budget",)),
    (("examples/product_template/*", "cmake/mosaico_product_*.cmake",
      "tools/validate_product_manifest.py", "tools/new_mosaico_product.py",
      "tools/verify_product_baseline.py", "tools/verify_release_metadata.py"),
     ("product_tooling_fast", "product_budget")),
)


def focused_tests(paths: list[str]) -> set[str]:
    tests, unknown = set(), []
    for name in paths:
        path = Path(name)
        if path.is_absolute():
            try:
                name = path.relative_to(ROOT).as_posix()
            except ValueError:
                raise ValueError(f"File is outside this framework: {path}") from None
        else:
            name = path.as_posix()
        if ".." in Path(name).parts:
            raise ValueError(f"File is outside this framework: {name}")
        matched = False
        for patterns, selected in FILE_CHECKS:
            if any(fnmatchcase(name, pattern) for pattern in patterns):
                tests.update(selected)
                matched = True
        if not matched:
            unknown.append(name)
    if unknown:
        raise ValueError("No focused route for: " + ", ".join(unknown) +
                         ". Choose --sim --tests REGEX from docs/DEVELOPMENT.md; "
                         "use --all only for a deliberate broad check.")
    if not tests:
        raise ValueError("No files selected")
    return tests


def checks_for_files(paths: list[str]) -> str:
    return "^(" + "|".join(re.escape(name) for name in sorted(focused_tests(paths))) + ")$"


def show_recent(count: int) -> int:
    """Read retained evidence without pretending it validates the current tree."""
    paths = sorted((ROOT / ".codex-runs/development").glob(
        "[0-9][0-9][0-9][0-9]*/result.json"))[-count:]
    print("Historical results only; source may have changed. No checks executed.")
    if not paths:
        print("No development results found.")
    for path in reversed(paths):
        try:
            result = json.loads(path.read_text())
            print(f"{path.parent.name}: exit={result['exit_code']} "
                  f"{result['seconds']}s scope={result['scope']} "
                  f"selection={result.get('test_filter') or 'default'}")
            for step in result["steps"]:
                print(f"  {Path(step['log']).stem}: exit={step['exit_code']} {step['seconds']}s")
            print(f"  logs: {path.parent}")
        except (OSError, ValueError, KeyError, TypeError) as exc:
            print(f"Unreadable result {path}: {exc}")
            return 1
    return 0


def retired_run_dirs(log_root: Path) -> list[Path]:
    """Select completed automatic runs older than either outcome's history."""
    kept = {True: 0, False: 0}
    retired = []
    for directory in sorted(log_root.iterdir(), reverse=True):
        if not RUN_DIR_NAME.fullmatch(directory.name) or directory.is_symlink():
            continue
        summary = directory / "result.json"
        if not summary.is_file() or summary.is_symlink():
            continue
        try:
            result = json.loads(summary.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if (not isinstance(result, dict)
                or result.get("scope") not in ("sim", "tooling")
                or type(result.get("exit_code")) is not int
                or not isinstance(result.get("steps"), list)):
            continue
        success = result["exit_code"] == 0
        if kept[success] == RUN_HISTORY_LIMIT:
            retired.append(directory)
        else:
            kept[success] += 1
    return retired


def run_step(command: list[str], log: Path, *, timeout: float = 300) -> dict:
    started = time.monotonic()
    with log.open("w", encoding="utf-8") as output:
        try:
            process = subprocess.Popen(command, cwd=ROOT, stdout=output,
                                       stderr=subprocess.STDOUT,
                                       start_new_session=True)
            try:
                code = process.wait(timeout=timeout)
            except (subprocess.TimeoutExpired, KeyboardInterrupt) as exc:
                # Terminate the whole build/test group, including child tools.
                # A stopped check must never be recorded as successful.
                try:
                    os.killpg(process.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                try:
                    process.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    pass
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                process.wait()
                code = 124 if isinstance(exc, subprocess.TimeoutExpired) else 130
                output.write(f"Check {'timed out' if code == 124 else 'interrupted'}\n")
        except OSError as exc:
            output.write(f"{exc}\n")
            code = 127
    elapsed = round(time.monotonic() - started, 3)
    print(f"{'PASS' if code == 0 else 'FAIL'} {log.stem}: {elapsed:.3f}s", flush=True)
    if code:
        from collections import deque
        with log.open(encoding="utf-8", errors="replace") as output:
            for line in deque(output, maxlen=16):
                print(line.rstrip()[:240])
    return {"command": command, "exit_code": code, "seconds": elapsed,
            "log": str(log)}


def cache_value(build: Path, name: str) -> str:
    cache = build / "CMakeCache.txt"
    if cache.is_file():
        for line in cache.read_text(encoding="utf-8").splitlines():
            if line.startswith(name + ":"):
                return line.partition("=")[2]
    return ""


def simulator_plan(args) -> tuple[Path, list, list, list]:
    build = (ROOT / args.build_dir).resolve()
    source = cache_value(build, "CMAKE_HOME_DIRECTORY")
    if source and Path(source).resolve() != (ROOT / "sim").resolve():
        raise ValueError(f"Build directory belongs to another project: {source}")
    configure = args.reconfigure or not source or not (build / "mosaico-test-targets.json").is_file()
    configure |= cache_value(build, "CMAKE_SUPPRESS_REGENERATION") in {"ON", "TRUE", "1"}
    cached_python = cache_value(build, "Python3_EXECUTABLE") or cache_value(build, "_Python3_EXECUTABLE")
    # A venv and the system interpreter may resolve to the same binary but have
    # different packages. Preserve the invocation path, not its symlink target.
    configure |= bool(cached_python and Path(cached_python).absolute() != Path(sys.executable).absolute())
    config = ["--config", args.config] if args.config else []
    build_command = ["cmake", "--build", str(build), *config,
                     "--parallel", str(args.jobs)]
    setup = ("configure", ["cmake", "-S", str(ROOT / "sim"), "-B", str(build),
                           f"-DPython3_EXECUTABLE={sys.executable}"]) if configure else (
        "refresh-catalog", [*build_command, "--target", "mosaico_test_catalog"])
    select = ["ctest", "--test-dir", str(build), "-L", "^fast$"]
    if args.config:
        select += ["-C", args.config]
    if args.tests:
        select += ["-R", args.tests]
    return build, setup, build_command, select


def selected_targets(catalog: dict, selected: dict, files: list[str] | None = None) -> list[str]:
    tests = selected.get("tests", [])
    if not tests:
        raise ValueError("No fast tests matched; check --tests or choose the relevant CTest tier explicitly")
    names = {test["name"] for test in tests}
    if files:
        missing = focused_tests(files) - names
        if missing:
            raise ValueError("File checks missing from fast CTest selection: " + ", ".join(sorted(missing)))
    return sorted({catalog[name] for name in names if name in catalog})


def check_no_skipped_tests(report: Path, expected: list[str], log: Path) -> dict:
    """Fail closed when CTest did not execute every selected test successfully."""
    code = 0
    try:
        suite = ET.parse(report).getroot()
        cases = suite.findall("testcase")
        if suite.tag != "testsuite" or not cases:
            raise ValueError("CTest report has no test cases")
        if int(suite.attrib["tests"]) != len(cases):
            raise ValueError("CTest report test count does not match its cases")
        if sorted(case.attrib["name"] for case in cases) != sorted(expected):
            raise ValueError("CTest report does not cover the selected tests")
        incomplete = [case.attrib["name"] for case in cases
                      if case.get("status") != "run" or any(
                          case.find(tag) is not None for tag in ("skipped", "failure", "error"))]
        if incomplete:
            raise ValueError("Selected tests skipped or unsuccessful: " + ", ".join(incomplete))
        nested_skips = [case.attrib["name"] for case in cases if re.search(
            r"^OK \([^\n]*\bskipped=[1-9][0-9]*\)",
            case.findtext("system-out", ""), re.MULTILINE)]
        if nested_skips:
            raise ValueError("Selected unittest suites skipped cases: " + ", ".join(nested_skips))
        for field in ("skipped", "disabled", "failures", "errors"):
            if int(suite.get(field, "0")) != 0:
                raise ValueError(f"CTest report has {field}={suite.get(field)}")
        message = f"All {len(cases)} selected CTest tests executed successfully."
    except (OSError, ET.ParseError, ValueError, KeyError) as exc:
        code = 2
        message = f"Strict CTest check failed: {exc}"
    log.write_text(message + "\n", encoding="utf-8")
    print(f"{'PASS' if code == 0 else 'FAIL'} {log.stem}: {message}", flush=True)
    return {"command": [], "exit_code": code, "seconds": 0, "log": str(log)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", action="store_true", help="Incrementally build the host tests and run fast CTest checks")
    parser.add_argument("--files", nargs="+", help="Run focused checks for these task-owned files (not all dirty work)")
    parser.add_argument("--all", action="store_true", help="Explicitly select the broad tooling checks, or all fast tests with --sim")
    parser.add_argument("--build-dir", default="sim/build", help="Persistent host test directory, relative to the framework")
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 1, 8))
    parser.add_argument("--tests", help="CTest name regex within the fast tier; build only matching test targets")
    parser.add_argument("--no-skip", action="store_true",
                        help="Fail if any selected CTest test is skipped (requires --sim)")
    parser.add_argument("--last", type=int, nargs="?", const=1,
                        help="Read 1-5 recent result summaries without building or testing")
    parser.add_argument("--reconfigure", action="store_true", help="Explicitly refresh the host test configuration")
    parser.add_argument("--config", help="Configuration for a multi-config host test build")
    parser.add_argument("--timeout", type=float, default=300, help="Maximum seconds per step (default: 300)")
    parser.add_argument("--list", action="store_true", help="Print commands without running or creating files")
    args = parser.parse_args()
    if args.last is not None:
        if not 1 <= args.last <= 5 or args.sim or args.tests or args.files or args.all or args.reconfigure or args.config or args.list or args.no_skip:
            parser.error("--last accepts 1-5 and cannot be combined with execution options")
        return show_recent(args.last)
    if args.files:
        if args.tests or args.all:
            parser.error("--files cannot be combined with --tests or --all")
        try:
            args.tests = checks_for_files(args.files)
        except ValueError as exc:
            parser.error(str(exc))
        args.sim = True
        args.no_skip = True
    if not args.tests and not args.all:
        parser.error("Choose --files PATH..., --sim --tests REGEX, or explicitly --all; no full suite runs by default")
    if args.tests and args.all:
        parser.error("--all cannot be combined with --tests")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if not 0 < args.timeout < float("inf"):
        parser.error("--timeout must be a finite positive number")
    if (args.tests or args.reconfigure or args.config or args.no_skip) and not args.sim:
        parser.error("--tests, --reconfigure, --config and --no-skip require --sim")
    if args.sim:
        try:
            build, setup, build_command, select = simulator_plan(args)
        except ValueError as exc:
            parser.error(str(exc))
        steps = [setup, ("select-tests", [*select, "--show-only=json-v1"])]
    else:
        steps = [
            ("metadata", [sys.executable, str(ROOT / "tools/verify_release_metadata.py"), "--development"]),
            ("tooling-fast", [sys.executable, str(ROOT / "tools/run_product_tooling.py"), "--suite", "fast"]),
            ("workflow", [sys.executable, str(ROOT / "tools/test_development_workflow.py")]),
            ("agent-entrypoints", [sys.executable, str(ROOT / "tools/test_agent_entrypoints.py")]),
            ("gsp-fonts", [sys.executable, str(ROOT / "tools/test_gsp_fonts.py")]),
            ("gsp-icons", [sys.executable, str(ROOT / "tools/test_gsp_icons.py")]),
            ("gsp-scene", [sys.executable, str(ROOT / "tools/test_mosaico_scene_link.py")]),
        ]
    if args.list:
        for name, command in steps:
            print(f"{name}: {shlex.join(command)}")
        if args.sim:
            print("build: selected native test targets")
            print("ctest-fast: " + shlex.join([*select, "--parallel", str(args.jobs),
                                             "--output-on-failure", "--no-tests=error",
                                             *(["--output-junit", "<run-dir>/ctest.xml"] if args.no_skip else [])]))
            if args.no_skip:
                print("no-skip: require a report with every selected test executed successfully")
        return 0
    log_root = ROOT / ".codex-runs" / "development"
    log_root.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix=time.strftime("%Y%m%d-%H%M%S-"), dir=log_root))
    print(f"Development checks ({'sim' if args.sim else 'tooling'}); logs: {run_dir}", flush=True)
    results = []
    for name, command in steps:
        results.append(run_step(command, run_dir / f"{name}.log", timeout=args.timeout))
        if results[-1]["exit_code"]:
            break
        if name == "select-tests":
            try:
                catalog = json.loads((build / "mosaico-test-targets.json").read_text())
                selected = json.loads((run_dir / "select-tests.log").read_text())
                targets = selected_targets(catalog, selected, args.files)
                selected_names = [test["name"] for test in selected["tests"]]
            except (OSError, ValueError, KeyError) as exc:
                (run_dir / "selection-error.log").write_text(str(exc) + "\n")
                print(f"FAIL selection: {exc}")
                results.append({"command": [], "exit_code": 2, "seconds": 0,
                                "log": str(run_dir / "selection-error.log")})
                break
            if targets:
                build_targets = targets if args.tests else ["mosaico_fast_build"]
                steps.append(("build-selected", [*build_command, "--target", *build_targets]))
            steps.append(("ctest-fast", [*select, "--parallel", str(args.jobs),
                                         "--output-on-failure", "--no-tests=error",
                                         *(["--output-junit", str(run_dir / "ctest.xml")]
                                           if args.no_skip else [])]))
        if name == "ctest-fast" and args.no_skip:
            results.append(check_no_skipped_tests(
                run_dir / "ctest.xml", selected_names, run_dir / "no-skip.log"))
            if results[-1]["exit_code"]:
                break
    code = results[-1]["exit_code"]
    summary = run_dir / "result.json"
    pending_summary = summary.with_suffix(".tmp")
    pending_summary.write_text(json.dumps({
        "scope": "sim" if args.sim else "tooling", "exit_code": code,
        "test_filter": args.tests, "no_skip": args.no_skip,
        "requested_files": args.files,
        "seconds": round(sum(item["seconds"] for item in results), 3),
        "steps": results,
    }, indent=2) + "\n", encoding="utf-8")
    pending_summary.replace(summary)
    try:
        for retired in retired_run_dirs(log_root):
            if retired != run_dir:
                try:
                    shutil.rmtree(retired)
                except FileNotFoundError:
                    pass
    except OSError as exc:
        print(f"Could not trim development logs: {exc}", file=sys.stderr)
    print(f"DEV CHECKS: {'OK' if code == 0 else 'FAILED'}; this is not a release gate")
    return 0 if code == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
