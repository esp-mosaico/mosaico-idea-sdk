#!/usr/bin/env python3
"""Summarize Git path metadata without reading contents or deleting files."""

import argparse
from collections import defaultdict
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys


INSTRUCTIONS = {"AGENTS.md", "CLAUDE.md", "GEMINI.md", "SKILL.md", "WORKFLOW.md",
                "copilot-instructions.md"}
ARTIFACT_NAMES = {"build", "dist", "out", "output", "outputs", "tmp", "temp",
                  "logs", "coverage", "__pycache__", ".pytest_cache", ".mypy_cache",
                  ".ruff_cache", ".cache", ".codex-runs", ".benchmarks"}
TEST_PATH = re.compile(r"(^|/)(__tests__|tests?|specs?)(/|$)|"
                       r"(^|/)(test_.+|.+_tests?)\.[^/]+$|"
                       r"\.(test|spec)\.[^/]+$", re.IGNORECASE)


def git(root, *arguments):
    env = dict(os.environ, GIT_OPTIONAL_LOCKS="0", GIT_TERMINAL_PROMPT="0")
    result = subprocess.run(["git", "-C", str(root), *arguments],
                            capture_output=True, timeout=15, env=env)
    if result.returncode:
        raise ValueError(result.stderr.decode(errors="replace").strip()[:500])
    return result.stdout


def paths(root, options, scope):
    data = git(root, "ls-files", "-z", *options, "--", *scope)
    return {os.fsdecode(item) for item in data.split(b"\0") if item}


def summarize(root, scopes, limit):
    top = Path(os.fsdecode(git(root, "rev-parse", "--show-toplevel").rstrip(b"\n"))).resolve()
    if root != top:
        raise ValueError("Pass the repository root; restrict discovery with --scope RELPATH.")
    normalized = []
    for scope in scopes or ["."]:
        relative = Path(scope)
        if relative.is_absolute() or ".." in relative.parts or ".git" in relative.parts:
            raise ValueError("Scopes must be repository-relative paths without '..' or '.git'.")
        resolved = (root / relative).resolve()
        if not resolved.is_relative_to(root):
            raise ValueError("A scope resolves outside the repository.")
        normalized.append(relative.as_posix())
    spec = [] if "." in normalized else [f":(literal){value}" for value in normalized]
    tracked = paths(root, ("--cached",), spec)
    untracked = paths(root, ("--others", "--exclude-standard"), spec)
    ignored = paths(root, ("--others", "--ignored", "--exclude-standard",
                           "--directory", "--no-empty-directory"), spec)
    groups = {"instructions": [], "test_surface": [], "largest_files": []}
    areas = defaultdict(lambda: {"files": 0, "bytes": 0})
    skipped = defaultdict(int)
    parent_inside = {}
    hints = set()
    total_bytes = 0
    for name in sorted(tracked | untracked):
        path = root / name
        try:
            if path.parent not in parent_inside:
                parent_inside[path.parent] = path.parent.resolve().is_relative_to(root)
            if not parent_inside[path.parent]:
                skipped["outside_parent"] += 1
                continue
            info = path.lstat()
        except FileNotFoundError:
            skipped["missing"] += 1
            continue
        except OSError:
            skipped["stat_error"] += 1
            continue
        if stat.S_ISLNK(info.st_mode):
            skipped["symlink"] += 1
            continue
        if stat.S_ISDIR(info.st_mode):
            skipped["directory_or_submodule"] += 1
            continue
        if not stat.S_ISREG(info.st_mode):
            skipped["special_file"] += 1
            continue
        row = {"path": name, "bytes": info.st_size,
               "state": "tracked" if name in tracked else "untracked"}
        groups["largest_files"].append(row)
        total_bytes += info.st_size
        area = name.split("/", 1)[0] if "/" in name else "."
        areas[area]["files"] += 1
        areas[area]["bytes"] += info.st_size
        if path.name in INSTRUCTIONS or name.endswith(".mdc"):
            groups["instructions"].append(row)
        if TEST_PATH.search(name):
            groups["test_surface"].append(row)
        parts = Path(name).parts
        for index, part in enumerate(parts[:-1]):
            if part in ARTIFACT_NAMES:
                hints.add(Path(*parts[:index + 1]).as_posix() + "/")
                break
    surfaces = {}
    for label, rows in groups.items():
        surfaces[label] = {"files": len(rows), "bytes": sum(row["bytes"] for row in rows),
                           "examples": sorted(rows, key=lambda row: (-row["bytes"], row["path"]))[:limit]}
    return {
        "root": str(root), "scope": normalized,
        "counts": {"tracked_paths": len(tracked), "untracked_paths": len(untracked),
                   "regular_file_bytes": total_bytes},
        "surfaces": surfaces,
        "largest_areas": [dict(path=name, **data) for name, data in
                          sorted(areas.items(), key=lambda item: (-item[1]["bytes"], item[0]))[:limit]],
        "ignored_entries": {"count": len(ignored), "examples": sorted(ignored)[:limit]},
        "artifact_name_hints": {"count": len(hints), "examples": sorted(hints)[:limit]},
        "skipped_metadata": dict(sorted(skipped.items())),
        "limits": "Names/metadata only; Git compacts ignored directory entries where possible. "
                  "No content or recursive size scan; submodules are not recursed. "
                  "Test paths include fixtures; counts do not prove collection, disuse or token savings.",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("repo", type=Path, help="explicit repository root")
    parser.add_argument("--scope", action="append", help="relative file/directory; repeat to select areas")
    parser.add_argument("--limit", type=int, default=5, choices=range(1, 11),
                        metavar="1..10", help="maximum examples per group (default: 5)")
    args = parser.parse_args()
    try:
        report = summarize(args.repo.resolve(), args.scope, args.limit)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"Inventory failed: {error}", file=sys.stderr)
        return 1
    print(json.dumps(report, indent=2, ensure_ascii=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
