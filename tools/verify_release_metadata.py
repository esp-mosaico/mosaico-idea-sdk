#!/usr/bin/env python3
"""Verify that Mosaico IDEA SDK release metadata stays synchronized."""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from datetime import date
from pathlib import Path, PurePosixPath

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
)


SEMVER_CORE = r"(?:0|[1-9][0-9]*)"
SEMVER = rf"({SEMVER_CORE}\.{SEMVER_CORE}\.{SEMVER_CORE})"
PRODUCT_MOSAICO_NATIVE_COMPATIBILITY = ">=0.9.0"
PRODUCT_FRAMEWORK_COMPATIBILITIES = {
    PRODUCT_MOSAICO_NATIVE_COMPATIBILITY,
}
PRODUCT_CONTRACT_REVISION = 1
PRODUCT_SCAFFOLD_REVISION = 5
PRODUCT_ADAPTER_ABI = 3
PRODUCT_APPLICATION_PARTITION_BYTES = 0x700000
PRODUCT_ASSET_PARTITION_BYTES = 0x2F0000
PRODUCT_APPLICATION_REGION_BYTES = 0xDF0000
# This published tag predates dated release notes. Do not rewrite it or grant
# the exception to another commit/tag; every later published heading is pinned.
LEGACY_UNDATED_RELEASE_TAGS = {
    "v1.4.1": "3dfcf43ecf350f0a825b85168ecd2a9e4aad6e0d",
}
# mosaico-retained-test-2m-v2: esp-mosaico-utils Recovery owns the first
# five entries; the application region starts at 0x200000.
PRODUCT_TEMPLATE_PARTITIONS = (
    ("otadata", "data", "ota", 0x9000, 0x2000),
    ("phy_init", "data", "phy", 0xB000, 0x1000),
    ("sysmeta", "data", "nvs", 0xC000, 0x14000),
    ("vibe_mode", "app", "test", 0x20000, 0x1C0000),
    ("coredump", "data", "coredump", 0x1E0000, 0x20000),
    ("nvs", "data", "nvs", 0x200000, 0x10000),
    ("main_app", "app", "ota_0", 0x210000, 0x700000),
    ("model", "data", "spiffs", 0x910000, 0x60000),
    ("font", "data", "0x40", 0x970000, 0x3A0000),
    ("product_assets", "data", "spiffs", 0xD10000, 0x2F0000),
)
PRODUCT_TEMPLATE_SDKCONFIG = {
    "CONFIG_ESP_IRIS_TRANSPORT_USB": "y",
    "CONFIG_MOSAICO_IRIS_AUTO_ACCEPT": "y",
    "CONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS": "3000",
    "CONFIG_ESP_IRIS_OTA": "n",
    "CONFIG_ESP_IRIS_OTA_DEFAULT_VIA_RECOVERY": "y",
    "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "y",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_NONE": "n",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH": "y",
}

class ReleaseMetadataError(ValueError):
    """Raised when release metadata is missing or inconsistent."""


def _match(path: Path, pattern: str, label: str) -> str:
    try:
        content = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise ReleaseMetadataError(f"cannot read {label}: {path}: {exc}") from exc
    match = re.search(pattern, content, re.MULTILINE)
    if match is None:
        raise ReleaseMetadataError(f"cannot find {label} in {path}")
    return match.group(1)


def _read_json(path: Path, label: str) -> dict:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ReleaseMetadataError(f"cannot read {label}: {path}: {exc}") from exc
    if not isinstance(value, dict):
        raise ReleaseMetadataError(f"{label} must contain a JSON object: {path}")
    return value


def _read_product_partitions(
    path: Path,
) -> tuple[tuple[str, str, str, int, int], ...]:
    """Read the template partition layout without accepting implicit offsets."""

    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ReleaseMetadataError(
            f"cannot read product template partition table: {path}: {exc}"
        ) from exc
    partitions: list[tuple[str, str, str, int, int]] = []
    names: set[str] = set()
    for line_number, raw_line in enumerate(lines, 1):
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 5 or not fields[3] or not fields[4]:
            raise ReleaseMetadataError(
                "product template partition rows must declare explicit offsets "
                f"and sizes: {path}:{line_number}"
            )
        if any(fields[5:]):
            raise ReleaseMetadataError(
                "product template retained-recovery partitions must not add "
                f"flags or extra fields: {path}:{line_number}"
            )
        name, partition_type, subtype, offset_text, size_text = fields[:5]
        if name in names:
            raise ReleaseMetadataError(
                f"duplicate product template partition {name!r}: {path}:{line_number}"
            )
        names.add(name)
        try:
            offset = int(offset_text, 0)
            size = int(size_text, 0)
        except ValueError as exc:
            raise ReleaseMetadataError(
                "product template partition offsets and sizes must be numeric: "
                f"{path}:{line_number}"
            ) from exc
        partitions.append((name, partition_type, subtype, offset, size))
    return tuple(partitions)


def _read_sdkconfig_assignments(path: Path) -> dict[str, str]:
    """Return unambiguous CONFIG assignments from one defaults file."""

    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ReleaseMetadataError(
            f"cannot read product template sdkconfig defaults: {path}: {exc}"
        ) from exc
    assignments: dict[str, str] = {}
    for line_number, raw_line in enumerate(lines, 1):
        line = raw_line.strip()
        match = re.fullmatch(r"(CONFIG_[A-Za-z0-9_]+)=(.*)", line)
        if match is None:
            continue
        name, value = match.groups()
        if name in assignments:
            raise ReleaseMetadataError(
                f"duplicate product template sdkconfig assignment {name}: "
                f"{path}:{line_number}"
            )
        assignments[name] = value
    return assignments


def _require_empty_unreleased(content: str, label: str) -> None:
    section = re.search(
        r"^##[ \t]+Unreleased[ \t]*\n(?P<body>.*?)(?=^##[ \t]+)",
        content,
        re.MULTILINE | re.DOTALL,
    )
    if section is None or section.group("body").strip():
        raise ReleaseMetadataError(
            f"{label} Unreleased section must be present and empty"
        )


def _latest_release_version(content: str, label: str, semver_pattern: str) -> str:
    latest: str | None = None
    for heading in re.finditer(
        r"^##[ \t]+(?P<title>[^\r\n]+?)[ \t]*$", content, re.MULTILINE
    ):
        title = heading.group("title").strip()
        if title == "Unreleased":
            continue
        release = re.fullmatch(
            rf"(?P<version>{semver_pattern}) — "
            r"(?P<date>[0-9]{4}-[0-9]{2}-[0-9]{2})",
            title,
        )
        if release is None:
            raise ReleaseMetadataError(
                f"every {label} release heading must use "
                f"'## <SemVer> — YYYY-MM-DD': found '## {title}'"
            )
        release_date = release.group("date")
        try:
            date.fromisoformat(release_date)
        except ValueError as exc:
            raise ReleaseMetadataError(
                f"{label} release date is invalid: {release_date}"
            ) from exc
        following = content[heading.end() :]
        next_heading = re.search(r"^##[ \t]+", following, re.MULTILINE)
        body = following[: next_heading.start()] if next_heading else following
        if not body.strip():
            raise ReleaseMetadataError(
                f"{label} release section must contain an entry: {release.group('version')}"
            )
        if latest is None:
            latest = release.group("version")
    if latest is None:
        raise ReleaseMetadataError(f"cannot find latest dated {label} release")
    return latest


def _git_output(repository: Path, *arguments: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), *arguments],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ReleaseMetadataError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git command failed"
        raise ReleaseMetadataError(
            f"release commit verification failed: {reason}"
        )
    return result.stdout.strip()


def _parent_relative_path(
    repository: Path,
    relative: str,
    *,
    previous_ref: str = "HEAD^",
    current_ref: str = "HEAD",
) -> str:
    """Return the path ``relative`` occupied in ``previous_ref``.

    A release commit may rename a tracked version source (renaming a
    first-party component moves its manifest and headers). Follow the rename
    recorded in ``current_ref`` so the previous blob is still comparable;
    paths that were not renamed are returned unchanged.
    """

    result = run_no_replace(
        [
            "git", "-C", str(repository), "diff", "--name-status",
            "--find-renames", previous_ref, current_ref,
        ],
        check=False,
        capture_output=True,
        text=True,
    )
    if result.returncode != 0:
        return relative
    for line in result.stdout.splitlines():
        fields = line.split("\t")
        if len(fields) == 3 and fields[0].startswith("R") and fields[2] == relative:
            return fields[1]
    return relative


def _git_blob_optional(repository: Path, revision_path: str) -> str | None:
    """Return a blob, or None when that path does not exist in the revision."""

    try:
        result = run_no_replace(
            ["git", "-C", str(repository), "show", revision_path],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ReleaseMetadataError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        return None
    return result.stdout


def _verify_tagged_release_headings(repository: Path, changelog: str) -> None:
    for tag in _git_output(repository, "tag", "--list", "v[0-9]*").splitlines():
        if re.fullmatch(rf"v{SEMVER}", tag) is None:
            continue
        version = tag[1:]
        previous = _git_blob_optional(repository, f"refs/tags/{tag}:CHANGELOG.md")
        if previous is None:
            raise ReleaseMetadataError(f"tag {tag} has no CHANGELOG.md")
        pattern = rf"^##[ \t]+{re.escape(version)}[ \t]+—[^\r\n]*$"
        published = re.search(pattern, previous, re.MULTILINE)
        current = re.search(pattern, changelog, re.MULTILINE)
        if published is None and tag in LEGACY_UNDATED_RELEASE_TAGS:
            commit = _git_output(repository, "rev-parse", f"refs/tags/{tag}^{{commit}}")
            if commit == LEGACY_UNDATED_RELEASE_TAGS[tag]:
                continue
        if published is None or current is None or current.group() != published.group():
            raise ReleaseMetadataError(
                f"published release heading for {tag} must match its tagged CHANGELOG"
            )


def _git_blob(repository: Path, revision_path: str) -> str:
    try:
        result = run_no_replace(
            ["git", "-C", str(repository), "show", revision_path],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise ReleaseMetadataError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git command failed"
        raise ReleaseMetadataError(
            f"release commit verification failed: {reason}"
        )
    return result.stdout


def _changed_paths(repository: Path, old: str, new: str) -> set[str]:
    try:
        result = run_no_replace(
            [
                "git",
                "-C",
                str(repository),
                "diff",
                "--name-status",
                "-z",
                "--find-renames",
                "--find-copies",
                "--find-copies-harder",
                "--diff-filter=ACMRTD",
                old,
                new,
            ],
            check=False,
            capture_output=True,
        )
    except OSError as exc:
        raise ReleaseMetadataError(f"cannot execute git: {exc}") from exc
    if result.returncode != 0:
        reason = (
            os.fsdecode(result.stderr).strip()
            or os.fsdecode(result.stdout).strip()
            or "git command failed"
        )
        raise ReleaseMetadataError(
            f"release commit verification failed: {reason}"
        )

    fields = result.stdout.split(b"\0")
    if fields and fields[-1] == b"":
        fields.pop()
    paths: set[str] = set()
    index = 0
    while index < len(fields):
        try:
            status = fields[index].decode("ascii")
        except UnicodeDecodeError as exc:
            raise ReleaseMetadataError(
                "release commit verification found a non-ASCII Git status"
            ) from exc
        index += 1
        path_count = 2 if status.startswith(("R", "C")) else 1
        if not status or status[0] not in "ACMRTD" or index + path_count > len(fields):
            raise ReleaseMetadataError(
                "release commit verification cannot parse Git name-status output"
            )
        raw_paths = fields[index : index + path_count]
        if status.startswith("C"):
            raw_paths = raw_paths[1:]
        for raw_path in raw_paths:
            paths.add(os.fsdecode(raw_path))
        index += path_count
    return paths


def _require_default_index_flags(repository: Path) -> None:
    entries = _git_output(repository, "ls-files", "-v", "-z").split("\0")
    hidden = [entry for entry in entries if entry and not entry.startswith("H ")]
    if hidden:
        rendered = "\n".join(hidden[:20])
        if len(hidden) > 20:
            rendered += f"\n... and {len(hidden) - 20} more"
        raise ReleaseMetadataError(
            "release gate rejects non-default Git index flags (for example "
            f"assume-unchanged or skip-worktree):\n{rendered}"
        )


def _component_manifest_version(content: str, label: str) -> str:
    match = re.search(
        rf'^version:[ \t]+"(?P<version>{SEMVER[1:-1]})"[ \t]*$',
        content,
        re.MULTILINE,
    )
    if match is None:
        raise ReleaseMetadataError(
            f"cannot find stable X.Y.Z version in {label}"
        )
    return match.group("version")


def _verify_first_party_component_versions(
    repository: Path,
    changed_paths: set[str],
    delivery_paths: set[str],
    *,
    current_ref: str = "HEAD",
    previous_ref: str = "HEAD^",
) -> None:
    components: dict[str, set[str]] = {}
    for relative in changed_paths:
        parts = PurePosixPath(relative).parts
        if len(parts) < 3 or parts[0] != "components":
            continue
        components.setdefault(parts[1], set()).add(relative)

    for component, paths in sorted(components.items()):
        manifest_relative = f"components/{component}/idf_component.yml"
        manifest = repository / manifest_relative
        if not manifest.is_file():
            component_root = repository / "components" / component
            if not component_root.exists():
                # The whole component was deleted in this commit. Removing one is
                # a legitimate breaking change and there is no manifest left to
                # bump; the root SemVer and CHANGELOG carry it instead.
                continue
            raise ReleaseMetadataError(
                f"first-party component {component} has delivery changes but no "
                "current idf_component.yml"
            )
        current_content = _git_blob_optional(
            repository, f"{current_ref}:{manifest_relative}"
        )
        if current_content is None:
            raise ReleaseMetadataError(
                f"first-party component {component} has no manifest in {current_ref}: "
                f"{manifest_relative}"
            )
        current_version = _component_manifest_version(
            current_content, manifest_relative
        )

        previous = run_no_replace(
            [
                "git", "-C", str(repository), "show",
                f"{previous_ref}:{manifest_relative}",
            ],
            check=False,
            capture_output=True,
            text=True,
        )
        if previous.returncode == 0:
            previous_content = previous.stdout
            previous_version = _component_manifest_version(
                previous_content, f"parent {manifest_relative}"
            )
            previous_core = tuple(int(value) for value in previous_version.split("."))
        else:
            previous_content = ""
            previous_version = "0.0.0"
            previous_core = (0, 0, 0)

        version_pattern = rf'(^version:[ \t]+")({SEMVER[1:-1]})("[ \t]*$)'
        normalized_current = re.sub(
            version_pattern,
            r"\1<VERSION>\3",
            current_content,
            flags=re.MULTILINE,
        )
        normalized_previous = re.sub(
            version_pattern,
            r"\1<VERSION>\3",
            previous_content,
            flags=re.MULTILINE,
        )
        non_manifest_changes = paths - {manifest_relative}
        manifest_delivery_change = normalized_current != normalized_previous
        component_delivery_change = bool(non_manifest_changes) or manifest_delivery_change

        if not component_delivery_change:
            delivery_paths.discard(manifest_relative)
            continue
        if manifest_relative not in changed_paths:
            raise ReleaseMetadataError(
                f"first-party component {component} changes delivery files without "
                f"updating {manifest_relative} in the same commit"
            )
        current_core = tuple(int(value) for value in current_version.split("."))
        if current_core <= previous_core:
            raise ReleaseMetadataError(
                f"first-party component {component} delivery changed without a "
                "SemVer major/minor/patch increment in idf_component.yml: "
                f"{previous_version} -> {current_version}"
            )


def _verify_versioned_delivery_range(
    repository: Path,
    current_version: str,
    *,
    current_ref: str,
    previous_ref: str,
) -> None:
    """Verify one complete versioned delivery range."""

    changed_paths = _changed_paths(repository, previous_ref, current_ref)
    metadata_paths = {
        "CHANGELOG.md",
        "CMakeLists.txt",
        "README.md",
        "components/mosaico_core/idf_component.yml",
        "components/mosaico_core/include/mosaico_runtime.h",
    }
    missing = sorted(metadata_paths - changed_paths)
    if missing:
        raise ReleaseMetadataError(
            "release commit changes delivery files but does not update all version "
            "metadata in the same commit; missing: " + ", ".join(missing)
        )

    parent_cmake = _git_blob(repository, f"{previous_ref}:CMakeLists.txt")
    previous_match = re.search(
        rf'^set\(PROJECT_VER[ \t]+"{SEMVER}"\)', parent_cmake, re.MULTILINE
    )
    if previous_match is None:
        raise ReleaseMetadataError(
            "cannot find root PROJECT_VER in the parent release commit"
        )
    previous_version = previous_match.group(1)

    metadata_normalizers = {
        "CMakeLists.txt": (
            rf'(^set\(PROJECT_VER[ \t]+")({SEMVER[1:-1]})("\))',
            r"\1<VERSION>\3",
        ),
        "README.md": (
            rf'(^ESP32-S31 reference firmware v)({SEMVER[1:-1]})([,.])',
            r"\1<VERSION>\3",
        ),
        "components/mosaico_core/idf_component.yml": (
            rf'(^version:[ \t]+")({SEMVER[1:-1]})("[ \t]*$)',
            r"\1<VERSION>\3",
        ),
        "components/mosaico_core/include/mosaico_runtime.h": (
            rf'(^#define[ \t]+MOSAICO_FW_VERSION[ \t]+")({SEMVER[1:-1]})("[ \t]*$)',
            r"\1<VERSION>\3",
        ),
    }
    delivery_paths = changed_paths - {"CHANGELOG.md"}
    _verify_first_party_component_versions(
        repository,
        changed_paths,
        delivery_paths,
        current_ref=current_ref,
        previous_ref=previous_ref,
    )
    for relative, (pattern, replacement) in metadata_normalizers.items():
        if relative not in delivery_paths:
            continue
        current_content = _git_blob(repository, f"{current_ref}:{relative}")
        previous_relative = _parent_relative_path(
            repository,
            relative,
            previous_ref=previous_ref,
            current_ref=current_ref,
        )
        previous_content = _git_blob_optional(
            repository, f"{previous_ref}:{previous_relative}")
        if previous_content is None:
            # The path is new in this commit. Renaming a first-party
            # component moves its version sources, and the 2.x path may
            # survive as a deprecated alias, so git records an add rather
            # than a rename. With no parent blob this cannot be a
            # version-only edit, which is all this check rejects.
            continue
        normalized_current = re.sub(
            pattern, replacement, current_content, flags=re.MULTILINE
        )
        normalized_previous = re.sub(
            pattern, replacement, previous_content, flags=re.MULTILINE
        )
        if relative.endswith("mosaico_runtime.h"):
            firmware_comment = rf"(Firmware v)({SEMVER[1:-1]})"
            normalized_current = re.sub(
                firmware_comment, r"\1<VERSION>", normalized_current
            )
            normalized_previous = re.sub(
                firmware_comment, r"\1<VERSION>", normalized_previous
            )
        if normalized_current == normalized_previous:
            delivery_paths.remove(relative)
    if not delivery_paths:
        raise ReleaseMetadataError(
            "release gate requires delivery changes and their version metadata "
            "in the same commit; squash a metadata-only release commit with the "
            "implementation changes"
        )

    current_core = tuple(int(value) for value in current_version.split("."))
    previous_core = tuple(int(value) for value in previous_version.split("."))
    if current_core <= previous_core:
        raise ReleaseMetadataError(
            "release commit changes delivery files without a SemVer "
            f"major/minor/patch increment: {previous_version} -> {current_version}"
        )


def _verify_release_commit(repository: Path, current_version: str) -> None:
    top_level = Path(
        _git_output(repository, "rev-parse", "--show-toplevel")
    ).resolve()
    if top_level != repository:
        raise ReleaseMetadataError(
            f"release repository root differs from Git top level: {top_level}"
        )
    try:
        require_no_git_object_overrides(repository)
    except GitReleaseSecurityError as exc:
        raise ReleaseMetadataError(
            f"release gate rejects Git object identity overrides: {exc}"
        ) from exc
    _require_default_index_flags(repository)
    dirty = _git_output(repository, "status", "--porcelain", "--untracked-files=all")
    if dirty:
        raise ReleaseMetadataError(
            "release gate requires a clean committed worktree"
        )
    if _git_output(repository, "rev-parse", "--is-shallow-repository") == "true":
        raise ReleaseMetadataError(
            "release gate rejects shallow repositories because HEAD^ history "
            "is required"
        )

    parent = run_no_replace(
        ["git", "-C", str(repository), "rev-parse", "--verify", "HEAD^"],
        check=False,
        capture_output=True,
        text=True,
    )
    if parent.returncode != 0:
        return

    _verify_versioned_delivery_range(
        repository,
        current_version,
        current_ref="HEAD",
        previous_ref="HEAD^",
    )


def _verify_product_framework_metadata(repository: Path) -> None:
    validator = repository / "tools" / "validate_product_manifest.py"
    validator_mosaico_compatibility = _match(
        validator,
        r'^MOSAICO_NATIVE_BASELINE_COMPATIBILITY[ \t]*=[ \t]*"([^"]+)"[ \t]*$',
        "validator Mosaico native baseline compatibility",
    )
    validator_values = {
        "compatibility": validator_mosaico_compatibility,
        "revision": int(_match(
            validator,
            r"^BASELINE_REVISION[ \t]*=[ \t]*([0-9]+)[ \t]*$",
            "validator contract revision",
        )),
        "scaffold_revision": int(_match(
            validator,
            r"^PRODUCT_SCAFFOLD_REVISION[ \t]*=[ \t]*([0-9]+)[ \t]*$",
            "validator scaffold revision",
        )),
        "adapter_abi": int(_match(
            validator,
            r"^PRODUCT_ADAPTER_ABI[ \t]*=[ \t]*([0-9]+)[ \t]*$",
            "validator product adapter ABI",
        )),
    }
    template = _read_json(
        repository / "examples" / "product_template" / "product.json",
        "product template manifest",
    )
    schema = _read_json(
        repository / "schemas" / "mosaico-product.schema.json",
        "product manifest schema",
    )
    try:
        template_values = {
            "compatibility": template["baseline"]["compatibility"],
            "revision": template["baseline"]["revision"],
            "scaffold_revision": template["baseline"]["scaffold_revision"],
            "adapter_abi": template["adapter"]["abi_version"],
        }
        template_application_bytes = template["resources"]["budgets"][
            "firmware_flash_bytes"
        ]
        schema_baseline = schema["properties"]["baseline"]["properties"]
        schema_values = {
            "compatibility": PRODUCT_MOSAICO_NATIVE_COMPATIBILITY,
            "revision": schema_baseline["revision"]["const"],
            "scaffold_revision": schema_baseline["scaffold_revision"]["const"],
            "adapter_abi": schema["properties"]["adapter"]["properties"]
            ["abi_version"]["const"],
        }
        schema_application_bytes = schema["$defs"]["resourceSet"]["properties"][
            "firmware_flash_bytes"
        ]["maximum"]
        schema_asset_bytes = schema["$defs"]["resourceSet"]["properties"][
            "asset_flash_bytes"
        ]["maximum"]
    except (KeyError, TypeError) as exc:
        raise ReleaseMetadataError(
            f"product framework metadata is incomplete: missing {exc}"
        ) from exc
    validator_compatibilities = {validator_mosaico_compatibility}
    if validator_compatibilities != PRODUCT_FRAMEWORK_COMPATIBILITIES:
        raise ReleaseMetadataError(
            "validator compatibility ranges differ: "
            f"{sorted(validator_compatibilities)!r}"
        )
    schema_compatibilities = set(
        schema_baseline["compatibility"].get("enum", [])
    )
    if schema_compatibilities != PRODUCT_FRAMEWORK_COMPATIBILITIES:
        raise ReleaseMetadataError(
            "schema compatibility ranges differ: "
            f"{sorted(schema_compatibilities)!r}"
        )
    validator_application_bytes = int(
        _match(
            validator,
            r'^    "firmware_flash_bytes"[ \t]*:[ \t]*(0x[0-9A-Fa-f]+|[0-9]+),[ \t]*$',
            "validator firmware application budget",
        ),
        0,
    )
    if template_application_bytes != PRODUCT_APPLICATION_PARTITION_BYTES:
        raise ReleaseMetadataError(
            "product template application budget differs from the ota_0 partition: "
            f"template={template_application_bytes!r}"
        )
    if (
        validator_application_bytes != PRODUCT_APPLICATION_REGION_BYTES
        or schema_application_bytes != PRODUCT_APPLICATION_REGION_BYTES
    ):
        raise ReleaseMetadataError(
            "product application budget maximum differs from the application region: "
            f"validator={validator_application_bytes!r}, schema={schema_application_bytes!r}"
        )
    validator_asset_bytes = int(
        _match(
            validator,
            r'^    "asset_flash_bytes"[ \t]*:[ \t]*(0x[0-9A-Fa-f]+|[0-9]+),[ \t]*$',
            "validator product asset budget",
        ),
        0,
    )
    if (
        validator_asset_bytes != PRODUCT_APPLICATION_REGION_BYTES
        or schema_asset_bytes != PRODUCT_APPLICATION_REGION_BYTES
    ):
        raise ReleaseMetadataError(
            "product asset budget maximum differs from the application region: "
            f"validator={validator_asset_bytes!r}, schema={schema_asset_bytes!r}"
        )
    template_version = template.get("product", {}).get("version")
    template_changelog = (
        repository / "examples" / "product_template" / "CHANGELOG.md"
    ).read_text(encoding="utf-8")
    template_versions = {
        "product.json": template_version,
        "CMakeLists.txt": _match(
            repository / "examples" / "product_template" / "CMakeLists.txt",
            rf'^set\(PROJECT_VER[ \t]+"{SEMVER}"\)',
            "product template PROJECT_VER",
        ),
        "CHANGELOG": _latest_release_version(
            template_changelog,
            "product template CHANGELOG",
            SEMVER[1:-1],
        ),
    }
    if not isinstance(template_version, str) or any(
        version != template_version for version in template_versions.values()
    ):
        raise ReleaseMetadataError(
            "product template version metadata differs: "
            + ", ".join(
                f"{source}={version!r}"
                for source, version in template_versions.items()
            )
        )
    _require_empty_unreleased(
        template_changelog,
        "product template CHANGELOG",
    )
    runtime_adapter_abi = int(_match(
        repository / "components" / "mosaico_core" / "include" / "mosaico_product.h",
        r"^#define[ \t]+MOSAICO_PRODUCT_ABI_VERSION[ \t]+([0-9]+)u[ \t]*$",
        "runtime product adapter ABI",
    ))
    expected = {
        "compatibility": PRODUCT_MOSAICO_NATIVE_COMPATIBILITY,
        "revision": PRODUCT_CONTRACT_REVISION,
        "scaffold_revision": PRODUCT_SCAFFOLD_REVISION,
        "adapter_abi": PRODUCT_ADAPTER_ABI,
    }
    sources = {
        "validator": validator_values,
        "template": template_values,
        "schema": schema_values,
        "runtime": {**expected, "adapter_abi": runtime_adapter_abi},
    }
    mismatches = [
        f"{source}.{field}={actual!r} (expected {expected[field]!r})"
        for source, values in sources.items()
        for field, actual in values.items()
        if actual != expected[field]
    ]
    if mismatches:
        raise ReleaseMetadataError(
            "product framework release metadata differs: " + ", ".join(mismatches)
        )

    template_root = repository / "examples" / "product_template"
    partitions = _read_product_partitions(template_root / "partitions.csv")
    if partitions != PRODUCT_TEMPLATE_PARTITIONS:
        raise ReleaseMetadataError(
            "product template retained-recovery partition layout differs: "
            f"{partitions!r}"
        )

    sdkconfig = _read_sdkconfig_assignments(repository / "sdkconfig.mosaico.defaults")
    sdkconfig.update(_read_sdkconfig_assignments(template_root / "sdkconfig.defaults"))
    sdkconfig_mismatches = [
        f"{name}={sdkconfig.get(name)!r} (expected {value!r})"
        for name, value in PRODUCT_TEMPLATE_SDKCONFIG.items()
        if sdkconfig.get(name) != value
    ]
    if sdkconfig_mismatches:
        raise ReleaseMetadataError(
            "product template ESP-Iris/recovery sdkconfig differs: "
            + ", ".join(sdkconfig_mismatches)
        )
    template_cmake = (template_root / "CMakeLists.txt").read_text(encoding="utf-8")
    recovery_include = (
        'include("${MOSAICO_IDEA_SDK_ROOT}/cmake/'
        'mosaico_recovery_image.cmake")'
    )
    recovery_add = "mosaico_add_recovery_image()"
    project_marker = "project(mosaico_product_template)"
    project_position = template_cmake.find(project_marker)
    recovery_include_position = template_cmake.find(recovery_include)
    recovery_add_position = template_cmake.find(recovery_add)
    if (
        template_cmake.count(recovery_include) != 1
        or template_cmake.count(recovery_add) != 1
        or project_position < 0
        or not project_position < recovery_include_position < recovery_add_position
    ):
        raise ReleaseMetadataError(
            "product template must add retained recovery exactly once after project()"
        )
    for profile_marker in (
        'set(MOSAICO_BUILD_PROFILE "application" CACHE STRING',
        'STREQUAL "application"',
        "MOSAICO_CONFIGURED_BUILD_PROFILE",
    ):
        if profile_marker not in template_cmake:
            raise ReleaseMetadataError(
                "product template application build contract differs: "
                f"missing {profile_marker!r}"
            )

    main_cmake = (template_root / "main" / "CMakeLists.txt").read_text(
        encoding="utf-8"
    )
    if re.search(r"^[ \t]+mosaico_iris[ \t]*$", main_cmake, re.MULTILINE) is None:
        raise ReleaseMetadataError(
            "product template main component must privately require mosaico_iris"
        )
    main_source = (template_root / "main" / "main.c").read_text(encoding="utf-8")
    board_start = main_source.find("mosaico_board_start_ex(config)")
    iris_start = main_source.find("mosaico_iris_start()")
    if (
        '#include "mosaico_iris.h"' not in main_source
        or board_start < 0
        or iris_start < 0
        or board_start >= iris_start
    ):
        raise ReleaseMetadataError(
            "product template must start mosaico_iris after the live board UI"
        )
    _match(
        template_root / "main" / "idf_component.yml",
        r'^[ \t]+idf:[ \t]+(">=6\.1")[ \t]*$',
        "product template ESP-IDF requirement",
    )


def verify_release_metadata(repository: Path, *, release_gate: bool = False,
                            development: bool = False) -> str:
    """Return the common release version or raise on any mismatch."""

    if development and release_gate:
        raise ReleaseMetadataError("development mode cannot be combined with the release gate")
    repository = repository.resolve()
    changelog = (repository / "CHANGELOG.md").read_text(encoding="utf-8")
    versions = {
        "root PROJECT_VER": _match(
            repository / "CMakeLists.txt",
            rf'^set\(PROJECT_VER[ \t]+"{SEMVER}"\)',
            "root PROJECT_VER",
        ),
        "mosaico_core component": _match(
            repository / "components" / "mosaico_core" / "idf_component.yml",
            rf'^version:[ \t]+"{SEMVER}"[ \t]*$',
            "mosaico_core component version",
        ),
        "MOSAICO_FW_VERSION": _match(
            repository / "components" / "mosaico_core" / "include" / "mosaico_runtime.h",
            rf'^#define[ \t]+MOSAICO_FW_VERSION[ \t]+"{SEMVER}"[ \t]*$',
            "MOSAICO_FW_VERSION",
        ),
        "README": _match(
            repository / "README.md",
            rf'^ESP32-S31 reference firmware v{SEMVER}[,.]',
            "README current firmware version",
        ),
        "CHANGELOG": _latest_release_version(
            changelog,
            "CHANGELOG",
            SEMVER[1:-1],
        ),
    }
    expected = versions["root PROJECT_VER"]
    mismatches = [
        f"{label}={version}"
        for label, version in versions.items()
        if version != expected
    ]
    if mismatches:
        raise ReleaseMetadataError(
            f"release metadata differs from PROJECT_VER={expected}: "
            + ", ".join(mismatches)
        )
    if not development:
        _require_empty_unreleased(changelog, "CHANGELOG")
    _verify_product_framework_metadata(repository)
    if release_gate:
        _verify_tagged_release_headings(repository, changelog)
        _verify_release_commit(repository, expected)
    return expected


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "repository",
        nargs="?",
        type=Path,
        default=Path(__file__).resolve().parents[1],
        help="Mosaico IDEA SDK repository root",
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--release-gate",
        action="store_true",
        help="Require the clean HEAD commit to version every delivery-file change",
    )
    mode.add_argument("--development", action="store_true",
                      help="Check synchronized metadata while allowing pending Unreleased notes")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        version = verify_release_metadata(
            args.repository, release_gate=args.release_gate, development=args.development
        )
    except ReleaseMetadataError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(f"{'DEVELOPMENT' if args.development else 'RELEASE'} METADATA VERIFIED: {version}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
