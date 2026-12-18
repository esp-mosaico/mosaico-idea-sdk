#!/usr/bin/env python3
"""Run scoped workflow checks or an explicitly selected clean acceptance job."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_gsp_tools  # noqa: E402
from mosaico_utils_paths import TOOLS_ROOT_REL  # noqa: E402
import verify_iris_source_pin  # noqa: E402
from setup_pinned_idf import verify_clean  # noqa: E402
from verify_release_environment import ESP_IDF_MASTER_COMMIT  # noqa: E402


def run(command: list[str]) -> None:
    subprocess.run(command, cwd=ROOT, check=True)


def recovery_policy_acceptance(idf: Path) -> None:
    """Verify the boot selector and NVS intent contracts from the pinned utils source."""
    evidence = ROOT / ".codex-runs/ci-recovery-policy"
    evidence.mkdir(parents=True, exist_ok=False)
    result = {"status": "FAIL", "policy_passed": False,
              "source": "utils_gitlink", "native_recovery_build": False,
              "device_io": False, "idf_commit": ESP_IDF_MASTER_COMMIT}
    def logged(command: list[str], name: str) -> str:
        process = subprocess.run(command, cwd=ROOT, text=True,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (evidence / name).write_text(process.stdout)
        status = "FAIL" if process.returncode else "PASS"
        print(f"{status}: Recovery policy; log: {evidence / name}", flush=True)
        if process.returncode:
            print("\n".join(line[:240] for line in process.stdout.splitlines()[-16:]),
                  flush=True)
        process.check_returncode()
        return process.stdout

    try:
        problems = verify_iris_source_pin.verify(ROOT)
        if problems:
            raise RuntimeError("Recovery policy source is not pinned: " + "; ".join(problems))
        utils = ROOT / verify_iris_source_pin.UTILS
        result["utils_commit"] = subprocess.check_output(
            ["git", "-C", str(utils), "rev-parse", "HEAD"], text=True).strip()
        project = utils / "vibe-mode"
        if not project.is_dir():
            project = utils / "esp-mosaico-vibe-mode/firmware/vibe-mode"
        checker = project / "tools/check_boot_policy.py"
        if checker.is_file():
            sources = (checker, project / "bootloader_components/main/bootloader_start.c")
            result["source_sha256"] = {
                str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
                for path in sources}
            output = logged([sys.executable, str(checker), "--candidate-project", str(project),
                             "--idf-path", str(idf)], "policy.log")
            executed = re.search(r"(?m)^Ran ([1-9][0-9]*) tests? in ", output)
            if executed is None or re.search(r"(?m)^OK \([^\n]*\bskipped=[1-9][0-9]*\)", output):
                raise RuntimeError("Recovery policy tests must execute without skipped cases")
            metadata = [json.loads(line) for line in output.splitlines()
                        if line.startswith('{"idf_commit":')]
            bootloader = str(sources[1].relative_to(ROOT))
            if (len(metadata) != 1 or metadata[0].get("idf_commit") != ESP_IDF_MASTER_COMMIT or
                    metadata[0].get("candidate_bootloader_sha256") != result["source_sha256"][bootloader] or
                    not isinstance(metadata[0].get("compiled_host_cases"), int) or
                    metadata[0]["compiled_host_cases"] < int(executed.group(1))):
                raise RuntimeError("Recovery policy result is missing matching compiled-source provenance")
            result["unittest_methods"] = int(executed.group(1))
            result["compiled_host_cases"] = metadata[0]["compiled_host_cases"]
            result["compiled_source"] = metadata[0]
        else:
            tools_root = ROOT / TOOLS_ROOT_REL
            boot_test = tools_root / "tests/test_mosaico_boot.py"
            bootloader = tools_root / "bootloader_components/main/bootloader_start.c"
            sources = (boot_test, bootloader)
            result["source_sha256"] = {
                str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
                for path in sources}
            runner = (
                "import importlib.util, pathlib, shutil, sys, tempfile; "
                "p = pathlib.Path(sys.argv[1]); "
                "spec = importlib.util.spec_from_file_location('test_mosaico_boot', p); "
                "mod = importlib.util.module_from_spec(spec); "
                "spec.loader.exec_module(mod); "
                "fns = [getattr(mod, k) for k in dir(mod) if k.startswith('test_') and callable(getattr(mod, k))]; "
                "[((fn(pathlib.Path(d)) if fn.__code__.co_argcount else fn()), shutil.rmtree(d), print('PASS', fn.__name__)) "
                "for fn in fns for d in [tempfile.mkdtemp(prefix='boot-test-')]]\n"
                "print(f'Ran {len(fns)} tests')"
            )
            output = logged([sys.executable, "-c", runner, str(boot_test)], "policy.log")
            executed = re.search(r"(?m)^Ran ([1-9][0-9]*) tests$", output)
            if executed is None:
                raise RuntimeError("Recovery boot tests must execute without skipped cases")
            result["unittest_methods"] = int(executed.group(1))
            result["compiled_host_cases"] = int(executed.group(1))
        result["policy_passed"] = True
        result["status"] = "PASS"
    finally:
        (evidence / "result.json").write_text(json.dumps(result, indent=2) + "\n")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("job", choices=("workflow", "host", "firmware", "parity"))
    args = parser.parse_args(argv)
    if args.job == "workflow":
        run([sys.executable, str(ROOT / "tools/check_dev.py"),
             "--files", "AGENTS.md", ".gitlab-ci.yml",
             "--build-dir", "sim/build-ci-workflow"])
        print("WORKFLOW CHECKS PASS; firmware, product behavior and UI acceptance were not executed.")
        return 0
    idf = Path(os.environ["IDF_PATH"]).resolve()
    verify_clean(idf, ESP_IDF_MASTER_COMMIT)
    if verify_iris_source_pin.main([]):
        return 1
    if check_gsp_tools.main([]):
        return 1
    build = ROOT / f"build-ci-{args.job}"
    if build.exists():
        raise RuntimeError(f"CI requires a fresh build directory: {build}")
    template = ROOT / "examples/product_template"
    template_build = template / "build-ci-firmware"
    if args.job == "firmware" and template_build.exists():
        raise RuntimeError(f"CI requires a fresh build directory: {template_build}")
    locks = [ROOT / "dependencies.lock", template / "dependencies.lock"]
    def lock_hashes() -> dict[str, str]:
        return {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
                for path in locks}
    before = lock_hashes()
    command = [sys.executable, str(idf / "tools/idf.py"), "-B", str(build)]
    try:
        if args.job == "firmware":
            for project, output, name in ((ROOT, build, "reference"),
                                          (template, template_build, "template")):
                run([sys.executable, str(ROOT / "skills/idf-low-noise-build/scripts/idf_low_noise_build.py"),
                     "--project", str(project), "--idf-path", str(idf),
                     "--log-dir", str(ROOT / ".codex-runs" / f"ci-firmware-{name}"),
                     "build", "--build-dir", str(output)])
                if verify_iris_source_pin.main(["--build-dir", str(output)]):
                    return 1
        else:
            # Resolve the committed lock on the exact target before the host
            # gates use esp-gsp's bridge. A missing package must never skip.
            run([*command, "reconfigure"])
            if verify_iris_source_pin.main(["--build-dir", str(build)]):
                return 1
            if args.job == "host":
                run([sys.executable, str(ROOT / "tools/check_dev.py"), "--sim", "--all", "--no-skip",
                     "--build-dir", "sim/build-ci", "--timeout", "1800"])
                run([sys.executable, str(ROOT / "tools/test_gsp_product_runtime.py"),
                     "--out", str(ROOT / ".codex-runs/ci-product-runtime"),
                     "--build-dir", str(ROOT / "sim/build-ci-product-gsp")])
                recovery_policy_acceptance(idf)
            else:
                run([sys.executable, str(ROOT / "tools/framework_ui_acceptance.py"),
                     "--out", str(ROOT / ".codex-runs/ci-framework-ui"),
                     "--build-dir", str(ROOT / "sim/build-ci-parity-gsp")])
    finally:
        after = lock_hashes()
        report = ROOT / ".codex-runs" / f"ci-{args.job}-inputs.json"
        report.parent.mkdir(parents=True, exist_ok=True)
        report.write_text(json.dumps({"idf_commit": ESP_IDF_MASTER_COMMIT,
                                     "dependencies_lock_before": before,
                                     "dependencies_lock_after": after,
                                     "lock_unchanged": before == after}, indent=2) + "\n")
        if after != before:
            raise RuntimeError("CI changed a committed dependency lock; review dependency inputs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
