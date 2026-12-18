#!/usr/bin/env python3
"""Verify a product's committed, clean Mosaico IDEA SDK submodule."""

from __future__ import annotations

import argparse
import configparser
import json
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

from git_release_security import (
    GitReleaseSecurityError,
    require_no_git_object_overrides,
    run_no_replace,
)


SUBMODULE_PATH = "third_party/mosaico-idea-sdk"
FRAMEWORK_MARKER = Path("cmake/mosaico_baseline.cmake")
BASELINE_VALIDATOR = Path("tools/validate_product_manifest.py")
GIT_OBJECT_RE = re.compile(r"^[0-9a-f]{40,64}$")
PRODUCT_SCAFFOLD_REVISION = 5
PRODUCT_IDF_EXTENSION = Path("idf_ext.py")
BASELINE_IDF_EXTENSION = Path("examples/product_template/idf_ext.py")
# mosaico-retained-test-2m-v2: the esp-mosaico-utils Recovery owns the
# first five entries; the application region starts at 0x200000.
CANONICAL_PRODUCT_PARTITIONS = (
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
NORMAL_RECOVERY_CONFIG = {
    "CONFIG_ESP_IRIS_ENABLE": "y",
    "CONFIG_ESP_IRIS_TRANSPORT_USB": "y",
    "CONFIG_ESP_IRIS_TRANSPORT_TCP": "n",
    "CONFIG_ESP_IRIS_OTA": "n",
    "CONFIG_ESP_IRIS_OTA_DEFAULT_VIA_RECOVERY": "y",
    "CONFIG_ESP_IRIS_OTA_ALLOW_APPLICATION_FALLBACK": "n",
    # The esp-mosaico-utils Recovery shares sysmeta with the application and
    # reads a System Update result back through the application's inventory.
    "CONFIG_ESP_IRIS_LAYOUT_ID": '"mosaico-retained-test-2m-v2"',
    "CONFIG_ESP_IRIS_NVS_PARTITION_NAME": '"sysmeta"',
    "CONFIG_ESP_IRIS_SYSTEM_INVENTORY": "y",
    "CONFIG_MOSAICO_IRIS_AUTO_ACCEPT": "y",
    "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "y",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_NONE": "n",
    "CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH": "y",
}


class BaselineVerificationError(ValueError):
    """Raised when a product baseline is not reproducibly selected."""


def _is_framework_checkout(path: Path) -> bool:
    return (path / FRAMEWORK_MARKER).is_file()


@dataclass(frozen=True)
class BaselineVerification:
    """Successful verification details for reporting and tests."""

    mode: str
    product_root: Path
    baseline_root: Path
    gitlink: str | None
    baseline_head: str
    baseline_dirty: bool


def _run(command: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    try:
        return run_no_replace(
            command,
            cwd=cwd,
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError as exc:
        raise BaselineVerificationError(
            f"cannot execute {command[0]}: {exc}"
        ) from exc


def _git(root: Path, *arguments: str) -> str:
    result = _run(["git", *arguments], root)
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "git command failed"
        raise BaselineVerificationError(reason)
    return result.stdout.strip()


def _require_git_root(root: Path, label: str) -> None:
    try:
        top_level = Path(_git(root, "rev-parse", "--show-toplevel")).resolve()
    except BaselineVerificationError as exc:
        raise BaselineVerificationError(f"{label} is not a Git repository: {root}: {exc}") from exc
    if top_level != root:
        raise BaselineVerificationError(
            f"{label} must be an independent Git repository root: {root}; "
            f"detected {top_level}"
        )
    try:
        require_no_git_object_overrides(root)
    except GitReleaseSecurityError as exc:
        raise BaselineVerificationError(
            f"{label} rejects Git object identity overrides: {exc}"
        ) from exc


def _require_default_index_flags(root: Path, label: str) -> None:
    entries = _git(root, "ls-files", "-v", "-z").split("\0")
    hidden = [entry for entry in entries if entry and not entry.startswith("H ")]
    if hidden:
        rendered = "\n".join(hidden[:20])
        if len(hidden) > 20:
            rendered += f"\n... and {len(hidden) - 20} more"
        raise BaselineVerificationError(
            f"{label} has non-default Git index flags (for example "
            f"assume-unchanged or skip-worktree):\n{rendered}"
        )


def _read_committed_submodule(product_root: Path) -> tuple[str, str]:
    try:
        gitmodules = _git(product_root, "show", "HEAD:.gitmodules")
    except BaselineVerificationError as exc:
        raise BaselineVerificationError(
            "the product HEAD must commit .gitmodules and the "
            f"{SUBMODULE_PATH} submodule"
        ) from exc

    parser = configparser.ConfigParser(interpolation=None, strict=True)
    try:
        parser.read_string(gitmodules)
    except configparser.Error as exc:
        raise BaselineVerificationError(f"committed .gitmodules is invalid: {exc}") from exc

    matches: list[tuple[str, str]] = []
    for section in parser.sections():
        if not section.startswith('submodule "'):
            continue
        if parser.get(section, "path", fallback="").strip() != SUBMODULE_PATH:
            continue
        url = parser.get(section, "url", fallback="").strip()
        if not url:
            raise BaselineVerificationError(
                f"committed submodule {SUBMODULE_PATH} has no URL"
            )
        matches.append((section, url))
    if len(matches) != 1:
        raise BaselineVerificationError(
            f"committed .gitmodules must declare {SUBMODULE_PATH} exactly once"
        )

    tree_entry = _git(product_root, "ls-tree", "HEAD", "--", SUBMODULE_PATH)
    fields = tree_entry.split(None, 3)
    if len(fields) != 4 or fields[0] != "160000" or fields[1] != "commit":
        raise BaselineVerificationError(
            f"product HEAD does not contain a Git submodule at {SUBMODULE_PATH}"
        )
    gitlink = fields[2]
    if not GIT_OBJECT_RE.fullmatch(gitlink):
        raise BaselineVerificationError(f"invalid product gitlink object: {gitlink}")
    return gitlink, matches[0][1]


def _inspect_baseline_git(baseline_root: Path) -> tuple[str, bool]:
    _require_git_root(baseline_root, "baseline")
    _require_default_index_flags(baseline_root, "pinned baseline")
    head = _git(baseline_root, "rev-parse", "--verify", "HEAD")
    if not GIT_OBJECT_RE.fullmatch(head):
        raise BaselineVerificationError(f"invalid baseline HEAD object: {head}")
    dirty = bool(
        _git(baseline_root, "status", "--porcelain", "--untracked-files=all")
    )
    return head, dirty


def _require_clean_product_pin(product_root: Path) -> None:
    status = _git(
        product_root,
        "status",
        "--porcelain=v1",
        "--untracked-files=normal",
        "--",
        ".gitmodules",
        SUBMODULE_PATH,
    )
    if status:
        raise BaselineVerificationError(
            "product baseline pin has staged or unstaged changes; commit the "
            ".gitmodules and gitlink update before release verification"
        )


def _validate_manifest_contract(product_root: Path, baseline_root: Path) -> None:
    manifest = product_root / "product.json"
    validator = baseline_root / BASELINE_VALIDATOR
    if not manifest.is_file():
        raise BaselineVerificationError(f"product manifest does not exist: {manifest}")
    if not validator.is_file():
        raise BaselineVerificationError(
            f"selected baseline does not contain its manifest validator: {validator}"
        )
    result = _run([sys.executable, str(validator), str(manifest)], product_root)
    if result.returncode != 0:
        reason = result.stderr.strip() or result.stdout.strip() or "validator failed"
        raise BaselineVerificationError(f"product manifest contract failed:\n{reason}")


def _read_scaffold_text(path: Path, label: str, errors: list[str]) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        errors.append(f"cannot read {label}: {path}: {exc}")
        return ""


def _without_cmake_comments(content: str) -> str:
    """Remove CMake comments so contract markers cannot live in dead text."""

    content = re.sub(
        r"#\[(?P<equals>=*)\[.*?\](?P=equals)\]",
        "",
        content,
        flags=re.DOTALL,
    )
    cleaned: list[str] = []
    for raw_line in content.splitlines():
        quoted = False
        escaped = False
        line: list[str] = []
        for character in raw_line:
            if escaped:
                line.append(character)
                escaped = False
                continue
            if character == "\\" and quoted:
                line.append(character)
                escaped = True
                continue
            if character == '"':
                quoted = not quoted
                line.append(character)
                continue
            if character == "#" and not quoted:
                break
            line.append(character)
        cleaned.append("".join(line))
    return "\n".join(cleaned)


@dataclass(frozen=True)
class _CMakeCall:
    name: str
    start: int
    end: int
    arguments: str
    depth: int


def _cmake_commands(content: str) -> list[_CMakeCall]:
    """Parse physical-line CMake commands and record their control-block depth."""

    pattern = re.compile(
        r"(?m)^[ \t]*(?P<name>[A-Za-z_][A-Za-z0-9_]*)[ \t]*\("
    )
    openers = {
        "block": "endblock",
        "foreach": "endforeach",
        "function": "endfunction",
        "if": "endif",
        "macro": "endmacro",
        "while": "endwhile",
    }
    closers = {closer: opener for opener, closer in openers.items()}
    stack: list[str] = []
    calls: list[_CMakeCall] = []
    search_from = 0
    while True:
        match = pattern.search(content, search_from)
        if match is None:
            break
        parenthesis_depth = 1
        quoted = False
        escaped = False
        index = match.end()
        while index < len(content) and parenthesis_depth:
            character = content[index]
            if escaped:
                escaped = False
                index += 1
                continue
            if quoted:
                if character == "\\":
                    escaped = True
                elif character == '"':
                    quoted = False
                index += 1
                continue
            if character == '"':
                quoted = True
                index += 1
                continue
            bracket = re.match(r"\[(?P<equals>=*)\[", content[index:])
            if bracket is not None:
                terminator = "]" + bracket.group("equals") + "]"
                bracket_end = content.find(
                    terminator, index + bracket.end()
                )
                if bracket_end < 0:
                    index = len(content)
                    break
                index = bracket_end + len(terminator)
                continue
            if character == "(":
                parenthesis_depth += 1
            elif character == ")":
                parenthesis_depth -= 1
            index += 1
        if parenthesis_depth:
            break

        name = match.group("name").lower()
        if name in closers and stack and stack[-1] == closers[name]:
            stack.pop()
        call = _CMakeCall(
            name=name,
            start=match.start(),
            end=index,
            arguments=content[match.end() : index - 1],
            depth=len(stack),
        )
        calls.append(call)
        if name in openers:
            stack.append(name)
        search_from = index
    return calls


def _cmake_arguments(call: _CMakeCall) -> str:
    return re.sub(r"\s+", " ", call.arguments).strip()


def _cmake_block_end(
    commands: list[_CMakeCall], opener: _CMakeCall, closer: str
) -> _CMakeCall | None:
    return next(
        (
            call
            for call in commands
            if call.start > opener.start
            and call.name == closer
            and call.depth == opener.depth
        ),
        None,
    )


def _cmake_first_branch_end(
    commands: list[_CMakeCall], opener: _CMakeCall, block_end: _CMakeCall
) -> int:
    alternate = next(
        (
            call
            for call in commands
            if opener.end < call.start < block_end.start
            and call.name in {"else", "elseif"}
            and call.depth == opener.depth + 1
        ),
        None,
    )
    return alternate.start if alternate is not None else block_end.start


def _read_sdkconfig_defaults(
    path: Path, label: str, errors: list[str]
) -> dict[str, str]:
    content = _read_scaffold_text(path, label, errors)
    assignments: dict[str, str] = {}
    for line_number, raw_line in enumerate(content.splitlines(), 1):
        line = raw_line.strip()
        match = re.fullmatch(r"(CONFIG_[A-Za-z0-9_]+)=(.*)", line)
        unset = re.fullmatch(r"#\s*(CONFIG_[A-Za-z0-9_]+)\s+is not set", line)
        if match is not None:
            name, value = match.groups()
        elif unset is not None:
            name, value = unset.group(1), "n"
        else:
            continue
        if name in assignments:
            errors.append(f"{label} assigns {name} more than once ({path}:{line_number})")
        else:
            assignments[name] = value
    return assignments


def _read_product_partitions(
    path: Path, errors: list[str]
) -> tuple[tuple[str, str, str, int, int], ...]:
    content = _read_scaffold_text(path, "product partition table", errors)
    result: list[tuple[str, str, str, int, int]] = []
    names: set[str] = set()
    for line_number, raw_line in enumerate(content.splitlines(), 1):
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) not in {5, 6} or (len(fields) == 6 and fields[5]):
            errors.append(
                "product partition rows must have five fields and no flags: "
                f"{path}:{line_number}"
            )
            continue
        name, partition_type, subtype, offset_text, size_text = fields[:5]
        if name in names:
            errors.append(f"duplicate product partition {name!r}: {path}:{line_number}")
            continue
        names.add(name)
        try:
            offset = int(offset_text, 0)
            size = int(size_text, 0)
        except ValueError:
            errors.append(
                "product partition offsets and sizes must be explicit integers: "
                f"{path}:{line_number}"
            )
            continue
        result.append((name, partition_type, subtype, offset, size))
    return tuple(result)


def _validate_profile_cmake(product_root: Path, errors: list[str]) -> None:
    path = product_root / "CMakeLists.txt"
    cmake = _without_cmake_comments(
        _read_scaffold_text(path, "product CMake scaffold", errors)
    )
    if not cmake:
        return

    commands = _cmake_commands(cmake)
    top_level = [call for call in commands if call.depth == 0]
    all_sets = [call for call in commands if call.name == "set"]
    all_unsets = [call for call in commands if call.name == "unset"]
    sets = [call for call in top_level if call.name == "set"]
    conditionals = [call for call in top_level if call.name == "if"]

    if not any(
        re.fullmatch(
            rf"MOSAICO_PRODUCT_SCAFFOLD_REVISION_IMPLEMENTED\s+{PRODUCT_SCAFFOLD_REVISION}",
            _cmake_arguments(call),
            re.IGNORECASE,
        )
        for call in sets
    ):
        errors.append(
            f"CMake must implement product scaffold revision {PRODUCT_SCAFFOLD_REVISION}"
        )
    profile_sets = [
        call
        for call in all_sets
        if re.match(
            r"MOSAICO_BUILD_PROFILE\b", _cmake_arguments(call), re.IGNORECASE
        )
    ]
    if (
        len(profile_sets) != 1
        or re.match(
            r'^MOSAICO_BUILD_PROFILE\s+"application"\s+CACHE\s+STRING\b',
            _cmake_arguments(profile_sets[0]) if profile_sets else "",
            re.IGNORECASE,
        )
        is None
        or any(
            re.match(
                r"MOSAICO_BUILD_PROFILE\b",
                _cmake_arguments(call),
                re.IGNORECASE,
            )
            for call in all_unsets
        )
    ):
        errors.append("CMake must default MOSAICO_BUILD_PROFILE to application")

    allowed_profile_guards = [
        call
        for call in conditionals
        if re.fullmatch(
            r'NOT\s+MOSAICO_BUILD_PROFILE\s+STREQUAL\s+"application"',
            _cmake_arguments(call),
            re.IGNORECASE,
        )
    ]
    allowed_profile_end = (
        _cmake_block_end(commands, allowed_profile_guards[0], "endif")
        if len(allowed_profile_guards) == 1
        else None
    )
    allowed_profile_branch_end = (
        _cmake_first_branch_end(
            commands, allowed_profile_guards[0], allowed_profile_end
        )
        if allowed_profile_end is not None
        else -1
    )
    if allowed_profile_end is None or not any(
        call.name == "message"
        and call.depth == 1
        and allowed_profile_guards[0].end
        < call.start
        < allowed_profile_branch_end
        and re.match(r"FATAL_ERROR\b", _cmake_arguments(call), re.IGNORECASE)
        for call in commands
    ):
        errors.append("CMake must reject profiles other than application")

    profile_guard: _CMakeCall | None = None
    profile_cache: str | None = None
    for conditional in conditionals:
        match = re.fullmatch(
            r"DEFINED\s+(?P<cache>[A-Za-z_][A-Za-z0-9_]*)\s+AND\s+"
            r"NOT\s+(?P=cache)\s+STREQUAL\s+MOSAICO_BUILD_PROFILE",
            _cmake_arguments(conditional),
            re.IGNORECASE,
        )
        if match is not None:
            profile_guard = conditional
            profile_cache = match.group("cache")
            break
    guard_end = (
        _cmake_block_end(commands, profile_guard, "endif")
        if profile_guard is not None
        else None
    )
    guard_branch_end = (
        _cmake_first_branch_end(commands, profile_guard, guard_end)
        if profile_guard is not None and guard_end is not None
        else -1
    )
    if profile_guard is None or guard_end is None or not any(
        call.name == "message"
        and call.depth == 1
        and profile_guard.end < call.start < guard_branch_end
        and re.match(r"FATAL_ERROR\b", _cmake_arguments(call), re.IGNORECASE)
        for call in commands
    ):
        errors.append("CMake must fail when a build directory changes profile")
    else:
        cache_sets = [
            call
            for call in all_sets
            if re.match(
                rf"{re.escape(profile_cache or '')}\b",
                _cmake_arguments(call),
                re.IGNORECASE,
            )
        ]
        cache_unsets = [
            call
            for call in all_unsets
            if re.match(
                rf"{re.escape(profile_cache or '')}\b",
                _cmake_arguments(call),
                re.IGNORECASE,
            )
        ]
        if (
            len(cache_sets) != 1
            or cache_sets[0].start <= guard_end.end
            or re.match(
                rf'{re.escape(profile_cache or "")}\s+'
                r'"?\$\{MOSAICO_BUILD_PROFILE\}"?\s+CACHE\s+INTERNAL\b',
                _cmake_arguments(cache_sets[0]) if cache_sets else "",
                re.IGNORECASE,
            )
            is None
            or cache_unsets
        ):
            errors.append(
                "CMake must persist the selected profile in an internal cache entry"
            )

    # There is one application defaults file. Reject inherited or later
    # mutations instead of validating a second test-only configuration branch.
    defaults = [call for call in all_sets
                if re.match(r"SDKCONFIG_DEFAULTS\b", _cmake_arguments(call), re.I)]
    if (len(defaults) != 1 or defaults[0].depth != 0 or
            not re.fullmatch(
                r'SDKCONFIG_DEFAULTS\s+"\$\{CMAKE_CURRENT_LIST_DIR\}/sdkconfig\.defaults"',
                _cmake_arguments(defaults[0]), re.I) or
            any(re.search(r"\bSDKCONFIG_DEFAULTS\b", _cmake_arguments(call), re.I)
                for call in commands if call.name in {"list", "unset"})):
        errors.append("SDKCONFIG_DEFAULTS must select only the tracked sdkconfig.defaults")

    projects = [call for call in commands if call.name == "project"]
    idf_project_includes = [
        call
        for call in commands
        if call.name == "include"
        if "$ENV{IDF_PATH}/tools/cmake/project.cmake" in call.arguments
    ]
    flash_guard_includes = [
        call
        for call in commands
        if call.name == "include"
        if "${MOSAICO_IDEA_SDK_ROOT}/cmake/"
        "mosaico_retained_recovery_flash_guard.cmake" in call.arguments
    ]
    recovery_adds = [
        call
        for call in commands
        if call.name == "mosaico_add_recovery_image"
        and not _cmake_arguments(call)
    ]
    recovery_includes = [
        call
        for call in commands
        if call.name == "include"
        if "${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_recovery_image.cmake"
        in call.arguments
    ]
    if (
        len(projects) != 1
        or projects[0].depth != 0
        or len(recovery_includes) != 1
        or recovery_includes[0].depth != 0
        or len(recovery_adds) != 1
        or recovery_adds[0].depth != 0
        or not projects[0].end < recovery_includes[0].start < recovery_adds[0].start
    ):
        errors.append(
            "CMake must include the framework recovery helper and add its image "
            "exactly once after project()"
        )
    if (
        len(projects) != 1
        or len(idf_project_includes) != 1
        or idf_project_includes[0].depth != 0
        or len(flash_guard_includes) != 1
        or flash_guard_includes[0].depth != 0
        or not idf_project_includes[0].end
        < flash_guard_includes[0].start
        < projects[0].start
    ):
        errors.append(
            "CMake must include the retained-recovery flash guard exactly once "
            "between the ESP-IDF project include and project()"
        )


def _without_c_comments(content: str) -> str:
    cleaned: list[str] = []
    index = 0
    quote: str | None = None
    escaped = False
    comment: str | None = None
    while index < len(content):
        character = content[index]
        following = content[index + 1] if index + 1 < len(content) else ""
        if comment == "line":
            if character in "\r\n":
                cleaned.append(character)
                comment = None
            else:
                cleaned.append(" ")
            index += 1
            continue
        if comment == "block":
            if character == "*" and following == "/":
                cleaned.extend((" ", " "))
                index += 2
                comment = None
            else:
                cleaned.append(character if character in "\r\n" else " ")
                index += 1
            continue
        if quote is not None:
            cleaned.append(character)
            if escaped:
                escaped = False
            elif character == "\\":
                escaped = True
            elif character == quote:
                quote = None
            index += 1
            continue
        if character in {'"', "'"}:
            quote = character
            cleaned.append(character)
            index += 1
            continue
        if character == "/" and following == "/":
            cleaned.extend((" ", " "))
            index += 2
            comment = "line"
            continue
        if character == "/" and following == "*":
            cleaned.extend((" ", " "))
            index += 2
            comment = "block"
            continue
        cleaned.append(character)
        index += 1
    return "".join(cleaned)


def _without_c_literals(content: str) -> str:
    cleaned: list[str] = []
    quote: str | None = None
    escaped = False
    for character in content:
        if quote is None:
            if character in {'"', "'"}:
                quote = character
                cleaned.append(" ")
            else:
                cleaned.append(character)
            continue
        cleaned.append(character if character in "\r\n" else " ")
        if escaped:
            escaped = False
        elif character == "\\":
            escaped = True
        elif character == quote:
            quote = None
    return "".join(cleaned)


def _matching_c_brace(content: str, opening: int) -> int | None:
    depth = 0
    for index in range(opening, len(content)):
        if content[index] == "{":
            depth += 1
        elif content[index] == "}":
            depth -= 1
            if depth == 0:
                return index
    return None


def _c_depth_at(content: str, position: int) -> int:
    return content[:position].count("{") - content[:position].count("}")


def _validate_main_entry(product_root: Path, errors: list[str]) -> None:
    """Enforce the baseline-owned, straight-line board-to-Iris startup seam."""

    component_path = product_root / "main" / "CMakeLists.txt"
    component = _without_cmake_comments(
        _read_scaffold_text(component_path, "product main component CMake", errors)
    )
    registrations = [
        call
        for call in _cmake_commands(component)
        if call.name == "idf_component_register"
    ]
    if len(registrations) != 1 or registrations[0].depth != 0:
        errors.append("main/CMakeLists.txt must register exactly one IDF component")
    else:
        body = registrations[0].arguments
        section = re.search(
            r"\bPRIV_REQUIRES\b(?P<values>.*?)(?="
            r"\b(?:SRCS|SRC_DIRS|EXCLUDE_SRCS|INCLUDE_DIRS|PRIV_INCLUDE_DIRS|"
            r"REQUIRES|LDFRAGMENTS|EMBED_FILES|EMBED_TXTFILES|KCONFIG|"
            r"KCONFIG_PROJBUILD|WHOLE_ARCHIVE)\b|$)",
            body,
            re.DOTALL,
        )
        if section is None or re.search(
            r'(?<!\S)"?mosaico_iris"?(?!\S)', section.group("values")
        ) is None:
            errors.append("the product main component must privately require mosaico_iris")

    source_path = product_root / "main" / "main.c"
    source_with_comments = _read_scaffold_text(
        source_path, "product firmware entry point", errors
    )
    source = _without_c_comments(source_with_comments)
    if re.search(
        r"^\s*#\s*include\s*[<\"]mosaico_iris\.h[>\"]\s*$",
        source,
        re.MULTILINE,
    ) is None:
        errors.append("main/main.c must include the public mosaico_iris.h header")

    code = _without_c_literals(source)
    all_iris_calls = list(re.finditer(r"\bmosaico_iris_start\s*\(", code))
    app_mains = list(
        re.finditer(r"\bvoid\s+app_main\s*\(\s*void\s*\)\s*\{", code)
    )
    contract_valid = len(app_mains) == 1
    if contract_valid:
        app_open = app_mains[0].end() - 1
        app_close = _matching_c_brace(code, app_open)
        contract_valid = app_close is not None
    if contract_valid:
        app_body = code[app_open + 1 : app_close]
        board_calls = list(
            re.finditer(r"\bmosaico_board_start_ex\s*\(", app_body)
        )
        guards = [
            guard
            for guard in re.finditer(
                r"\bif\s*\(\s*!\s*mosaico_board_start_ex\s*"
                r"\([^;{}]*\)\s*\)\s*\{",
                app_body,
                re.DOTALL,
            )
            if _c_depth_at(app_body, guard.start()) == 0
        ]
        iris_calls = list(re.finditer(r"\bmosaico_iris_start\s*\(", app_body))
        contract_valid = (
            len(board_calls) == 1
            and len(guards) == 1
            and len(iris_calls) == 1
            and len(all_iris_calls) == 1
        )
    if contract_valid:
        guard = guards[0]
        guard_open = guard.end() - 1
        guard_close = _matching_c_brace(app_body, guard_open)
        contract_valid = guard_close is not None
    if contract_valid:
        failure_body = app_body[guard_open + 1 : guard_close]
        failure_exits = [
            match
            for match in re.finditer(
                r"\breturn\s*;|\b(?:abort|esp_restart)\s*\(", failure_body
            )
            if _c_depth_at(failure_body, match.start()) == 0
        ]
        iris_call = iris_calls[0]
        between = app_body[guard_close + 1 : iris_call.start()]
        branching = any(
            _c_depth_at(between, match.start()) == 0
            for match in re.finditer(
                r"\b(?:if|for|while|do|switch|goto|return)\b|[{}]", between
            )
        )
        statement_start = max(
            app_body.rfind(";", guard_close + 1, iris_call.start()),
            guard_close,
        )
        expression_prefix = app_body[statement_start + 1 : iris_call.start()]
        conditional_expression = any(
            operator in expression_prefix for operator in ("&&", "||", "?")
        )
        contract_valid = (
            bool(failure_exits)
            and iris_call.start() > guard_close
            and _c_depth_at(app_body, iris_call.start()) == 0
            and not branching
            and not conditional_expression
        )
    if not contract_valid:
        errors.append(
            "main/main.c must call mosaico_iris_start() exactly once only after "
            "the baseline-owned straight-line fail-closed "
            "mosaico_board_start_ex() success guard"
        )


def _validate_recovery_defaults(
    product_root: Path, baseline_root: Path, errors: list[str]
) -> None:
    framework_path = baseline_root / "sdkconfig.mosaico.defaults"
    if not framework_path.is_file():
        errors.append(
            "selected baseline is missing sdkconfig.mosaico.defaults for scaffold validation"
        )
        framework: dict[str, str] = {}
    else:
        framework = _read_sdkconfig_defaults(
            framework_path, "framework sdkconfig defaults", errors
        )
    application_overlay = _read_sdkconfig_defaults(
        product_root / "sdkconfig.defaults", "product sdkconfig defaults", errors
    )
    application = {**framework, **application_overlay}

    def validate_accept_delay(config: dict[str, str], profile: str) -> None:
        raw_delay = config.get("CONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS", "")
        delay = int(raw_delay) if re.fullmatch(r"[0-9]+", raw_delay) else None
        if delay is None or not 1000 <= delay <= 30000:
            errors.append(
                f"{profile} recovery config requires "
                "CONFIG_MOSAICO_IRIS_ACCEPT_DELAY_MS in 1000..30000, "
                f"got {raw_delay or '<undefined>'}"
            )

    for name, expected in NORMAL_RECOVERY_CONFIG.items():
        if application.get(name) != expected:
            errors.append(
                f"application recovery config requires {name}={expected}, "
                f"got {application.get(name, '<undefined>')}"
            )
    validate_accept_delay(application, "application")



def _validate_idf_cli_guard(
    product_root: Path, baseline_root: Path, errors: list[str]
) -> None:
    baseline_guard = baseline_root / BASELINE_IDF_EXTENSION
    product_guard = product_root / PRODUCT_IDF_EXTENSION
    if baseline_guard.is_symlink() or not baseline_guard.is_file():
        errors.append(
            "selected baseline is missing its reviewed product-template idf_ext.py"
        )
        return
    if product_guard.is_symlink() or not product_guard.is_file():
        errors.append(
            "project-level idf_ext.py must be a regular file copied from the "
            "selected baseline scaffold"
        )
        return
    try:
        matches = product_guard.read_bytes() == baseline_guard.read_bytes()
    except OSError as error:
        errors.append(f"cannot read project-level idf_ext.py: {error}")
        return
    if not matches:
        errors.append(
            "project-level idf_ext.py must exactly match the selected baseline "
            "scaffold so retained-recovery CLI writes stay fail-closed"
        )


PRODUCT_FLASH_SIZE_BYTES = 0x1000000
PRODUCT_APP_REGION_START = 0x210000
PRODUCT_APP_ALIGN_BYTES = 0x10000
PRODUCT_DATA_ALIGN_BYTES = 0x1000
RECOVERY_AND_NVS_PREFIX = CANONICAL_PRODUCT_PARTITIONS[:6]
REQUIRED_APP_PARTITIONS = {
    "main_app": ("app", "ota_0"),
    "model": ("data", "spiffs"),
    "font": ("data", "0x40"),
    "product_assets": ("data", "spiffs"),
}


def _partitions_match_contract(
    partitions: tuple[tuple[str, str, str, int, int], ...],
) -> bool:
    if len(partitions) < len(RECOVERY_AND_NVS_PREFIX) + len(REQUIRED_APP_PARTITIONS):
        return False
    if partitions[: len(RECOVERY_AND_NVS_PREFIX)] != RECOVERY_AND_NVS_PREFIX:
        return False
    tail = partitions[len(RECOVERY_AND_NVS_PREFIX) :]
    cursor = PRODUCT_APP_REGION_START
    seen: dict[str, tuple[str, str, int, int]] = {}
    for name, ptype, subtype, offset, size in tail:
        align = PRODUCT_APP_ALIGN_BYTES if ptype == "app" else PRODUCT_DATA_ALIGN_BYTES
        if size <= 0 or offset < cursor or offset % align != 0 or size % align != 0:
            return False
        if offset + size > PRODUCT_FLASH_SIZE_BYTES:
            return False
        cursor = offset + size
        seen[name] = (ptype, subtype, offset, size)
    for req_name, (req_type, req_subtype) in REQUIRED_APP_PARTITIONS.items():
        entry = seen.get(req_name)
        if entry is None or (entry[0], entry[1]) != (req_type, req_subtype):
            return False
    if seen["main_app"][2] != PRODUCT_APP_REGION_START:
        return False
    return True


def _validate_scaffold_contract(product_root: Path, baseline_root: Path) -> None:
    """Validate baseline-owned scaffold semantics for the current revision."""

    manifest_path = product_root / "product.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        scaffold_revision = manifest["baseline"]["scaffold_revision"]
    except (OSError, UnicodeError, json.JSONDecodeError, KeyError, TypeError) as exc:
        raise BaselineVerificationError(
            f"cannot read product scaffold revision from {manifest_path}: {exc}"
        ) from exc
    if scaffold_revision != PRODUCT_SCAFFOLD_REVISION:
        return

    errors: list[str] = []
    _validate_idf_cli_guard(product_root, baseline_root, errors)
    _validate_profile_cmake(product_root, errors)
    partitions = _read_product_partitions(product_root / "partitions.csv", errors)
    if not _partitions_match_contract(partitions):
        errors.append(
            "partitions.csv must match the scaffold-5 mosaico-retained-test-2m-v2 "
            "layout (see the framework's examples/product_template/MIGRATION.md)"
        )
    _validate_recovery_defaults(product_root, baseline_root, errors)
    _validate_main_entry(product_root, errors)
    if errors:
        raise BaselineVerificationError(
            f"product scaffold revision {PRODUCT_SCAFFOLD_REVISION} contract failed:\n- "
            + "\n- ".join(errors)
        )


def verify_product_baseline(
    product_root: Path,
    baseline_root: Path | None = None,
    development_external: bool = False,
) -> BaselineVerification:
    """Verify a pinned release baseline or an explicit non-release checkout."""

    product_root = product_root.resolve()
    if not product_root.is_dir():
        raise BaselineVerificationError(f"product directory does not exist: {product_root}")
    default_baseline = (product_root / SUBMODULE_PATH).resolve()

    if development_external:
        if baseline_root is None:
            raise BaselineVerificationError(
                "--development-external requires --baseline-root"
            )
        selected_baseline = baseline_root.resolve()
        if not _is_framework_checkout(selected_baseline):
            raise BaselineVerificationError(
                f"development baseline is not Mosaico IDEA SDK: {selected_baseline}"
            )
        head, dirty = _inspect_baseline_git(selected_baseline)
        _validate_manifest_contract(product_root, selected_baseline)
        _validate_scaffold_contract(product_root, selected_baseline)
        return BaselineVerification(
            "development-external",
            product_root,
            selected_baseline,
            None,
            head,
            dirty,
        )

    selected_baseline = default_baseline
    if baseline_root is not None and baseline_root.resolve() != default_baseline:
        raise BaselineVerificationError(
            "an external --baseline-root is non-release only; add "
            "--development-external or verify the pinned submodule"
        )
    _require_git_root(product_root, "product")
    _require_default_index_flags(product_root, "product repository")
    gitlink, _url = _read_committed_submodule(product_root)
    if not _is_framework_checkout(selected_baseline):
        raise BaselineVerificationError(
            f"pinned baseline is not initialized at {selected_baseline}; run "
            "'git submodule update --init --recursive'"
        )
    head, dirty = _inspect_baseline_git(selected_baseline)
    if head != gitlink:
        raise BaselineVerificationError(
            f"baseline HEAD {head} does not match product gitlink {gitlink}; run "
            "'git submodule update --init --recursive'"
        )
    if dirty:
        raise BaselineVerificationError(
            "pinned baseline working tree is dirty; release verification requires "
            "the exact committed gitlink tree"
        )
    _require_clean_product_pin(product_root)
    _validate_manifest_contract(product_root, selected_baseline)
    _validate_scaffold_contract(product_root, selected_baseline)
    return BaselineVerification(
        "release", product_root, selected_baseline, gitlink, head, dirty
    )


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("product_root", type=Path, help="Product repository root")
    parser.add_argument(
        "--baseline-root",
        type=Path,
        help="Explicit checkout; non-release worktrees require --development-external",
    )
    parser.add_argument(
        "--development-external",
        action="store_true",
        help="Allow a dirty or external checkout without claiming release reproducibility",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        result = verify_product_baseline(
            args.product_root,
            args.baseline_root,
            args.development_external,
        )
    except BaselineVerificationError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    print(f"MODE: {result.mode}")
    print(f"PRODUCT ROOT: {result.product_root}")
    print(f"BASELINE ROOT: {result.baseline_root}")
    print(f"BASELINE HEAD: {result.baseline_head}")
    print(f"BASELINE CLEAN: {'no' if result.baseline_dirty else 'yes'}")
    if result.gitlink is not None:
        print(f"PRODUCT GITLINK: {result.gitlink}")
        print("PRODUCT BASELINE VERIFIED")
    else:
        print("WARNING: DEVELOPMENT ONLY; product gitlink was not verified")
        if result.baseline_dirty:
            print("WARNING: external baseline contains uncommitted or untracked files")
        print("PRODUCT BASELINE CONTRACT VERIFIED (NON-RELEASE)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
