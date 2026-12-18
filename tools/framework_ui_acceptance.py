#!/usr/bin/env python3
"""Validate current framework UI contracts across all four native GSP gates."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import importlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
GATES = ("chrome", "surface", "voice", "panel")
sys.path.insert(0, str(ROOT / "tools"))


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def gate_problems(name: str, report: dict, expected_states: set[str]) -> list[str]:
    problems = []
    required = {"status", "states", "baseline_problems"}
    required |= ({"event_problems"} if name == "surface" else {"answers"} if name == "voice"
                 else {"events", "view", "write_order", "transitions"} if name == "panel" else set())
    if not required.issubset(report):
        problems.append(f"{name}: required contract fields are missing: {sorted(required - report.keys())}")
    states = report.get("states", [])
    if report.get("status") != "PASS" or report.get("baseline_problems"):
        problems.append(f"{name}: current GSP regression reference failed")
    if len(states) != len(set(states)) or set(states) != expected_states:
        problems.append(f"{name}: state coverage differs from the full reference (quick/subset is insufficient)")
    for key in ("event_problems", "view", "write_order"):
        if report.get(key):
            problems.append(f"{name}: {key} failed")
    for key in ("events", "answers", "transitions"):
        if report.get(key, {}).get("problems"):
            problems.append(f"{name}: {key} failed")
    if name == "voice" and (not report.get("answers", {}).get("probes")
                            or not report.get("answers", {}).get("overflows")):
        problems.append("voice: hit and overflow answer coverage is missing")
    if name == "panel" and not report.get("events", {}).get("count"):
        problems.append("panel: input event coverage is missing")
    if name == "panel" and not report.get("transitions", {}).get("frames"):
        problems.append("panel: per-frame transition evidence is missing")
    return problems


def run(command: list[str], log: Path) -> int:
    with log.open("w") as stream:
        return subprocess.run(command, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT).returncode


def gate_states(name: str) -> tuple[object, list]:
    module = importlib.import_module(f"gsp_{name}_gate")
    script = module.build_states(False)
    if name == "panel":
        module.control_taps(script, False)
    return module, script.states


def parse_arguments(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_arguments(argv)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    problems: list[str] = []
    contracts = {}
    for name in GATES:
        directory = out / name
        directory.mkdir(exist_ok=True)
        report_path = directory / "report.json"
        report_path.unlink(missing_ok=True)
        code = run([sys.executable, str(ROOT / "tools" / f"gsp_{name}_gate.py"),
                    "--build-dir", str(args.build_dir.resolve()), "--jobs", str(args.jobs),
                    "--work-dir", str(directory / "run"), "--report", str(report_path),
                    "--sheets", str(directory / "changed")], directory / "run.log")
        baseline = json.loads((ROOT / "parity" / f"{name}_baseline.json").read_text())
        report = json.loads(report_path.read_text()) if report_path.exists() else {}
        gate_errors = gate_problems(name, report, set(baseline["frames"]))
        if code != 0:
            gate_errors.append(f"{name}: gate exit {code}; missing tools/skips cannot pass")
        problems.extend(gate_errors)
        module, states = gate_states(name)
        if set(state.name for state in states) != set(report.get("states", [])):
            gate_errors.append(f"{name}: reported full-run state metadata does not match the executed script")
            problems.append(gate_errors[-1])
        animated = {state.name: module.running_regions(state) for state in states} if name == "voice" else (
            {state.name: module.unsettled_boxes(state) for state in states} if name == "panel" else {})
        animated = {key: value for key, value in animated.items() if value}
        contracts[name] = {"status": "FAIL" if gate_errors else "PASS", "states": len(report.get("states", [])),
                           "reference_sha256": sha256(ROOT / "parity" / f"{name}_baseline.json"),
                           "existing_phase_exclusions": animated,
                           "whole_frame_exact_states": len(states) - len(animated),
                           "phase_excluded_states": len(animated),
                           "events": report.get("events"), "answers": report.get("answers"),
                           "transitions": report.get("transitions"), "problems": gate_errors}
    result = {"format": 1, "status": "FAIL" if problems else "PASS",
              "recorded_at_utc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
              "git_head": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
              "current_contracts": contracts, "problems": problems}
    (out / "report.json").write_text(json.dumps(result, indent=2) + "\n")
    for problem in problems:
        print(f"FRAMEWORK UI: {problem}")
    print(f"FRAMEWORK UI {result['status']}: {sum(item['states'] for item in contracts.values())} full-run states")
    return int(bool(problems))


if __name__ == "__main__":
    raise SystemExit(main())
