#!/usr/bin/env python3
"""Create a standalone product project from the reviewed Mosaico template."""

from __future__ import annotations

import argparse
import json
import re
import shlex
import shutil
import sys
from dataclasses import dataclass
from datetime import date
from pathlib import Path

from git_release_security import require_no_git_object_overrides, run_no_replace

from validate_product_manifest import (
    BASELINE_REVISION,
    MOSAICO_NATIVE_BASELINE_COMPATIBILITY,
    PRODUCT_SCAFFOLD_REVISION,
    PRODUCT_ID_RE,
    SEMVER_RE,
    validate_manifest,
)


REPOSITORY_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_TEMPLATE = REPOSITORY_ROOT / "examples" / "product_template"
EXCLUDED_DIRECTORIES = {
    ".git",
    ".cache",
    ".codex-runs",
    ".idea",
    ".vscode",
    "__pycache__",
    "managed_components",
}
EXCLUDED_FILES = {
    ".DS_Store",
    "sdkconfig",
    "sdkconfig.old",
}
DEFAULT_BUILD_CONFIG = {
    "common_sources": [],
    "firmware_sources": [],
    "simulator_sources": [],
    "include_dirs": [],
    "private_requires": [],
}
# Local components of the bundled BSP that the dependency lock records by path.
GENERATED_BSP_LOCK_COMPONENTS = (
    "esp-mosaico-bsp",
    "espressif__dhara",
    "espressif__spi_nand_flash",
)
# Upstream components the framework vendors; the lock records them by path.
VENDORED_LOCK_COMPONENTS = (
    "espressif__esp_xiaozhi",
    "espressif__mcp-c-sdk",
    "espressif__mqtt",
)

__all__ = (
    "REPOSITORY_ROOT",
    "DEFAULT_TEMPLATE",
    "EXCLUDED_DIRECTORIES",
    "EXCLUDED_FILES",
    "DEFAULT_BUILD_CONFIG",
    "BaselineGitInfo",
    "inspect_baseline_git",
    "format_baseline_pin_report",
    "generate_product",
    "main",
)


@dataclass(frozen=True)
class BaselineGitInfo:
    """Git identity reported after generating a product."""

    root: Path
    head: str | None
    remote: str | None
    dirty: bool | None
    error: str | None = None


def _git_output(root: Path, *arguments: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(root), *arguments],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ValueError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git command failed"
        raise ValueError(reason)
    return result.stdout.strip()


def inspect_baseline_git(root: Path = REPOSITORY_ROOT) -> BaselineGitInfo:
    """Return the exact local baseline identity without changing Git state."""

    root = root.resolve()
    try:
        top_level = Path(_git_output(root, "rev-parse", "--show-toplevel")).resolve()
        if top_level != root:
            raise ValueError(f"baseline root is inside another repository: {top_level}")
        require_no_git_object_overrides(root)
        head = _git_output(root, "rev-parse", "--verify", "HEAD")
        status_dirty = bool(
            _git_output(root, "status", "--porcelain", "--untracked-files=all")
        )
        index_entries = _git_output(root, "ls-files", "-v", "-z").split("\0")
        hidden_index_flags = any(
            entry and not entry.startswith("H ") for entry in index_entries
        )
        dirty = status_dirty or hidden_index_flags
    except ValueError as exc:
        return BaselineGitInfo(root, None, None, None, str(exc))

    try:
        remote = _git_output(root, "remote", "get-url", "origin")
    except ValueError:
        remote = None
    return BaselineGitInfo(root, head, remote, dirty)


def _publishable_git_remote(remote: str | None) -> str | None:
    """Return a network Git remote, never a machine-local filesystem path."""

    if remote is None:
        return None
    candidate = remote.strip()
    if not candidate:
        return None
    if candidate.startswith(("ssh://", "https://", "http://", "git://")):
        return candidate
    if re.fullmatch(r"[^/@\s:]+@[^/\s:]+:.+", candidate):
        return candidate
    return None


def format_baseline_pin_report(info: BaselineGitInfo) -> str:
    """Format an actionable, shell-safe submodule setup report."""

    publishable_remote = _publishable_git_remote(info.remote)
    remote = publishable_remote or "BASELINE_GIT_URL"
    pin_head = info.head if info.head is not None and info.dirty is False else None
    head = pin_head or "REVIEWED_BASELINE_COMMIT"
    dirty = "unknown" if info.dirty is None else ("yes" if info.dirty else "no")
    lines = [
        "=== MOSAICO IDEA SDK BASELINE PIN: ACTION REQUIRED ===",
        f"BASELINE ROOT: {info.root}",
        f"BASELINE HEAD: {info.head or 'unavailable'}",
        f"BASELINE REMOTE: {publishable_remote or 'unavailable'}",
        f"BASELINE DIRTY: {dirty}",
    ]
    if info.error is not None:
        lines.append(f"WARNING: baseline Git identity is unavailable: {info.error}")
    if info.dirty:
        lines.append(
            "WARNING: HEAD does not include the current dirty baseline changes. "
            "Commit reviewed baseline changes before pinning; publish that commit "
            "only when authorized and required by remote product consumers."
        )
        lines.append(
            "DO NOT PIN THE REPORTED HEAD. Do not rerun the generator into an "
            "existing product output. After committing the authorized baseline "
            "work, obtain its new clean commit and URL directly for the commands "
            "below."
        )
    if info.remote is not None and publishable_remote is None:
        lines.append(
            "WARNING: the configured origin is machine-local and was omitted; "
            "provide a reviewed network Git URL that contains the selected commit."
        )
    if publishable_remote is None or pin_head is None:
        lines.append(
            "WARNING: replace BASELINE_GIT_URL and REVIEWED_BASELINE_COMMIT "
            "with reviewed values before running these commands."
        )
    lines.extend(
        [
            "Run in the product repository after Git initialization:",
            f"git submodule add {shlex.quote(remote)} third_party/mosaico-idea-sdk",
            "git -C third_party/mosaico-idea-sdk checkout --detach " + shlex.quote(head),
            "git add .gitmodules third_party/mosaico-idea-sdk",
            "After an authorized workflow reviews and commits that dependency pin, run:",
            "python3 third_party/mosaico-idea-sdk/tools/verify_product_baseline.py .",
            "=== END MOSAICO IDEA SDK BASELINE PIN ===",
        ]
    )
    return "\n".join(lines)


def _copy_ignore(_directory: str, names: list[str]) -> set[str]:
    ignored: set[str] = set()
    for name in names:
        if name in EXCLUDED_DIRECTORIES or name in EXCLUDED_FILES:
            ignored.add(name)
        elif name == "build" or name.startswith("build-"):
            ignored.add(name)
        elif name.endswith((".pyc", ".pyo")):
            ignored.add(name)
    return ignored


def _read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def _replace_template_project(path: Path, project_name: str) -> None:
    """Replace the scaffold project marker exactly once."""

    text = _read_text(path)
    marker = "project(mosaico_product_template)"
    if text.count(marker) != 1:
        raise ValueError(
            f"template must contain exactly one {marker} in {path}"
        )
    path.write_text(
        text.replace(marker, f"project({project_name})"), encoding="utf-8"
    )


def _replace_template_version(path: Path, version: str) -> None:
    """Replace the scaffold's stable PROJECT_VER without pinning its release."""

    text = _read_text(path)
    pattern = re.compile(
        r'^set\(PROJECT_VER "(?:0|[1-9][0-9]*)\.'
        r'(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"\)$',
        re.MULTILINE,
    )
    updated, count = pattern.subn(f'set(PROJECT_VER "{version}")', text)
    if count != 1:
        raise ValueError(
            f"template must contain exactly one stable PROJECT_VER in {path}"
        )
    path.write_text(updated, encoding="utf-8")


def _generated_lock_paths() -> list[tuple[str, str, str]]:
    """Return (name, template path, product path) for local lock entries."""

    paths = [
        (
            component,
            f"../../third_party/esp-mosaico/components/{component}",
            "third_party/mosaico-idea-sdk/third_party/esp-mosaico/"
            f"components/{component}",
        )
        for component in GENERATED_BSP_LOCK_COMPONENTS
    ]
    # ESP-Iris comes from the framework's esp-mosaico-utils submodule.
    paths.append(
        (
            "esp_iris",
            "../../third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris",
            "third_party/mosaico-idea-sdk/third_party/esp-mosaico-utils/"
            "ESP-Iris/components/esp_iris",
        )
    )
    # The upstream components the framework carries (vendor/README.md).
    paths.extend(
        (
            component,
            f"../../vendor/{component}",
            f"third_party/mosaico-idea-sdk/vendor/{component}",
        )
        for component in VENDORED_LOCK_COMPONENTS
    )
    return paths


def _rewrite_generated_dependency_lock(path: Path) -> None:
    """Point copied local dependencies at the product's pinned gitlink."""

    text = _read_text(path)
    iris = re.search(r"^  esp_iris:\n(.*?)(?=^  [^ ]|\Z)", text, re.MULTILINE | re.DOTALL)
    iris_git = False
    if iris is not None and re.search(r"^      type: git$", iris.group(1), re.MULTILINE):
        declaration = _read_text(REPOSITORY_ROOT / "components/mosaico_iris/idf_component.yml")
        expected = {key: value.strip().strip('\"\'') for key, value in re.findall(
            r"^    (git|version|path):\s*(.+)$", declaration, re.MULTILINE)}
        actual = {key: value.strip().strip('\"\'') for key, value in re.findall(
            r"^\s+(git|version|path):\s*(.+)$", iris.group(1), re.MULTILINE)}
        if not expected or actual != expected:
            raise ValueError("template dependency lock must preserve the reviewed ESP-Iris git pin")
        iris_git = True
    for name, template_path, product_path in _generated_lock_paths():
        if name == "esp_iris" and iris_git:
            continue
        template_count = text.count(f"path: {template_path}")
        product_count = text.count(f"path: {product_path}")
        if template_count == 1 and product_count == 0:
            text = text.replace(f"path: {template_path}", f"path: {product_path}")
        elif template_count != 0 or product_count != 1:
            raise ValueError(
                "template dependency lock must contain exactly one reviewed "
                f"local path for {name}"
            )
    path.write_text(text, encoding="utf-8")


def _validate_name(value: str, option: str) -> None:
    if not value.strip():
        raise ValueError(f"{option} must not be empty")
    if len(value) > 96:
        raise ValueError(f"{option} must not exceed 96 characters")
    if any(ord(character) < 32 for character in value):
        raise ValueError(f"{option} must not contain control characters")


def generate_product(
    template: Path,
    output: Path,
    product_id: str,
    name_zh: str,
    name_en: str,
    version: str,
) -> Path:
    """Generate one product and return its validated manifest path."""

    if not PRODUCT_ID_RE.fullmatch(product_id):
        raise ValueError("product id must be a lowercase kebab-case identifier")
    if not SEMVER_RE.fullmatch(version):
        raise ValueError(
            "version must use stable X.Y.Z without leading zeros, prerelease, "
            "or build metadata"
        )
    _validate_name(name_zh, "--name-zh")
    _validate_name(name_en, "--name-en")

    template = template.resolve()
    output = output.resolve()
    if not template.is_dir():
        raise ValueError(f"template directory does not exist: {template}")
    try:
        output.relative_to(REPOSITORY_ROOT.resolve())
    except ValueError:
        pass
    else:
        raise ValueError(
            "output must be created outside the Mosaico IDEA SDK repository"
        )
    if output.exists():
        raise ValueError(f"output already exists: {output}")
    try:
        output.relative_to(template)
    except ValueError:
        pass
    else:
        raise ValueError("output must not be created inside the template directory")

    try:
        shutil.copytree(template, output, ignore=_copy_ignore)
        _rewrite_generated_dependency_lock(output / "dependencies.lock")
        manifest_path = output / "product.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["baseline"] = {
            "compatibility": MOSAICO_NATIVE_BASELINE_COMPATIBILITY,
            "revision": BASELINE_REVISION,
            "scaffold_revision": PRODUCT_SCAFFOLD_REVISION,
        }
        manifest["product"]["id"] = product_id
        manifest["product"]["version"] = version
        manifest["product"]["name"] = {"zh": name_zh, "en": name_en}
        manifest.setdefault("build", DEFAULT_BUILD_CONFIG.copy())
        manifest_path.write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )

        cmake_identifier = "mosaico_" + product_id.replace("-", "_")
        _replace_template_project(output / "CMakeLists.txt", cmake_identifier)
        _replace_template_version(output / "CMakeLists.txt", version)
        (output / "CHANGELOG.md").write_text(
            "# Changelog\n\n"
            "## Unreleased\n\n"
            f"## {version} — {date.today().isoformat()}\n\n"
            "- Initialized the product from the Mosaico IDEA SDK scaffold "
            f"revision {PRODUCT_SCAFFOLD_REVISION}.\n"
            "- Added the retained esp-mosaico-utils Recovery, ESP-Iris USB "
            "control and\n"
            "  recovery-assisted OTA for normal firmware running from "
            "`ota_0`.\n"
            "- Added health-gated application acceptance.\n"
            "- Added the baseline-owned isolated firmware release gate and "
            "same-commit\n"
            "  product-version rules for every baseline gitlink or scaffold "
            "upgrade.\n"
            "- Restricted product release metadata to stable `X.Y.Z` versions "
            "without\n"
            "  leading zeros, prerelease suffixes or build metadata.\n"
            "- Routed routine status, logs and application OTA through ESP-Iris "
            "Gateway,\n"
            "  with `mosaico.py iris system-update` for layout and resource "
            "changes.\n",
            encoding="utf-8",
        )

        copy_path = output / "content" / "copy.json"
        copy_data = json.loads(copy_path.read_text(encoding="utf-8"))
        copy_data["home.title"] = {"zh": name_zh, "en": name_en}
        copy_path.write_text(
            json.dumps(copy_data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )

        readme_path = output / "README.md"
        readme = _read_text(readme_path)
        readme = readme.replace("example-product", product_id)
        readme_path.write_text(readme, encoding="utf-8")

        errors = validate_manifest(manifest_path)
        if errors:
            raise ValueError("generated manifest is invalid:\n" + "\n".join(errors))
        return manifest_path
    except Exception:
        if output.exists():
            shutil.rmtree(output, ignore_errors=True)
        raise


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--id", required=True, dest="product_id", help="Lowercase kebab-case id")
    parser.add_argument("--name-zh", required=True, help="Chinese product name")
    parser.add_argument("--name-en", required=True, help="English product name")
    parser.add_argument(
        "--version", default="1.0.0", help="Stable product version X.Y.Z"
    )
    parser.add_argument("--output", required=True, type=Path, help="New project directory")
    parser.add_argument(
        "--template",
        type=Path,
        default=DEFAULT_TEMPLATE,
        help="Template directory (defaults to examples/product_template)",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        manifest = generate_product(
            args.template,
            args.output,
            args.product_id,
            args.name_zh,
            args.name_en,
            args.version,
        )
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(f"PRODUCT CREATED: {manifest.parent}")
    print(f"MANIFEST: {manifest}")
    print(format_baseline_pin_report(inspect_baseline_git()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
