#!/usr/bin/env python3
"""Install AGENTS.md as the shared coding-agent entry point.

Codex and Cursor read AGENTS.md directly. Claude Code imports it from
CLAUDE.md and may also use the framework's task-specific skills.
Existing project instructions are preserved; managed pointers are refreshed.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
from pathlib import Path

SKILLS = (
    "coding-agent-workflow",
    "mosaico-new-product",
    "mosaico-product-release",
    "mosaico-flash-verify",
    "mosaico-font-regen",
)
POINTER_MARK = "<!-- mosaico-agent-entrypoints -->"
POINTER_END = "<!-- /mosaico-agent-entrypoints -->"
FRAMEWORK_ROOT = Path(__file__).resolve().parents[1]


def _link_path(target: Path, start: Path) -> str:
    """Symlink target, relative whenever the two share a real common root.

    A relative link keeps resolving when the whole tree is cloned or moved,
    which is the normal case for a workspace holding the framework beside its
    products. Only a genuinely unrelated location needs an absolute link.
    """
    try:
        relative = os.path.relpath(target, start)
    except ValueError:  # different drive on Windows
        return str(target)
    if os.path.commonpath([str(target), str(start)]) == os.path.sep:
        return str(target)
    return relative


def _doc_path(target: Path, start: Path) -> str:
    """Path to print inside documentation, optimised for a human reader.

    Same reasoning as the links, except a long ``../../../..`` chain in prose
    is unreadable and invites a wrong manual edit, so fall back sooner.
    """
    try:
        relative = os.path.relpath(target, start)
    except ValueError:
        return str(target)
    if relative.count("..") > 2:
        return str(target)
    return relative


def _skill_source(name: str) -> Path:
    """Framework directory a project receives for one skill.

    A skill every agent shares is maintained in ``.agents/skills``. The
    framework's own ``.claude/skills`` entry for it is only a pointer file,
    because release trees refuse tracked symbolic links, so install the shared
    directory itself; its relative references then resolve in the project.
    """
    shared = FRAMEWORK_ROOT / ".agents" / "skills" / name
    if shared.is_dir():
        return shared
    return FRAMEWORK_ROOT / ".claude" / "skills" / name


def install_claude(destination: Path, mode: str) -> list[str]:
    done = install_agents_md(destination)
    done += install_claude_memory(destination)
    skills_root = destination / ".claude" / "skills"
    skills_root.mkdir(parents=True, exist_ok=True)
    sources = [(name, _skill_source(name)) for name in SKILLS]
    sources.append(
        (
            "idf-low-noise-build",
            FRAMEWORK_ROOT / "skills" / "idf-low-noise-build",
        )
    )
    for name, source in sources:
        if not source.is_dir():
            print(f"  missing framework skill: {source}", file=sys.stderr)
            continue
        target = skills_root / name
        if target.is_symlink() or target.exists():
            if target.is_dir() and not target.is_symlink():
                shutil.rmtree(target)
            else:
                target.unlink()
        if mode == "copy":
            shutil.copytree(source, target)
        else:
            target.symlink_to(_link_path(source, skills_root))
        done.append(f".claude/skills/{name}")
    return done


def install_claude_memory(destination: Path) -> list[str]:
    """Import the project's shared instructions without copying their content."""
    path = destination / "CLAUDE.md"
    if path.is_symlink():
        if path.resolve() == (destination / "AGENTS.md").resolve():
            return []
        raise ValueError("CLAUDE.md links to another file; preserving that file")
    existing = path.read_text(encoding="utf-8") if path.exists() else ""
    fence = None
    for line in existing.splitlines():
        stripped = line.strip()
        match = re.match(r"^(`{3,}|~{3,})", stripped)
        if match:
            marker = match.group(1)
            if fence is None:
                fence = marker
            elif marker[0] == fence[0] and len(marker) >= len(fence):
                fence = None
            continue
        if fence is None and stripped == "@AGENTS.md":
            return []
    path.write_text("@AGENTS.md\n" + ("\n" + existing if existing else ""),
                    encoding="utf-8")
    return ["CLAUDE.md"]


def _remove_generated_cursor_pointer(destination: Path) -> list[str]:
    """Remove known routing stubs while leaving custom rules intact."""
    path = destination / ".cursor/rules/mosaico-workflows.mdc"
    if not path.is_file():
        return []
    text = path.read_text(encoding="utf-8")
    if not text.startswith("---\n"):
        return []
    parts = text.split("---", 2)
    if len(parts) != 3:
        return []
    body = parts[2].strip()
    body = re.sub(r"`(?:[^`\n]+/)?AGENTS\.md`", "`AGENTS.md`", body)
    body = re.sub(r"`(?:[^`\n]+/)?docs/DEVELOPMENT\.md`",
                  "`docs/DEVELOPMENT.md`", body)
    known = {
        "# Mosaico workflows\n\n"
        "Use `AGENTS.md` for task routing and shared project rules. Start with the\n"
        "change map in `docs/DEVELOPMENT.md`; open the procedure for the current task.",
        "# Mosaico product workflows\n\n"
        "Follow this product's `AGENTS.md` for framework location, task routing and\n"
        "development commands. Read the procedure for the current task.",
    }
    if body not in known:
        return []
    path.unlink()
    return ["removed .cursor/rules/mosaico-workflows.mdc"]


def install_cursor(destination: Path) -> list[str]:
    """Cursor reads the same AGENTS.md as Codex; no MDC wrapper is needed."""
    return install_agents_md(destination) + _remove_generated_cursor_pointer(destination)


def install_agents_md(destination: Path) -> list[str]:
    path = destination / "AGENTS.md"
    if path.is_symlink():
        raise ValueError("AGENTS.md is a symlink; preserving its target")
    existing = path.read_text(encoding="utf-8") if path.is_file() else "# AGENTS.md\n"
    prefix = _doc_path(FRAMEWORK_ROOT, destination)
    block = f"""
{POINTER_MARK}
## Mosaico IDEA SDK

Shared editing rules:
`{prefix}/.agents/skills/coding-agent-workflow/references/development-rules.md`.
Workflow optimization: `{prefix}/.agents/skills/coding-agent-workflow/SKILL.md`.
Keep product commands and deployment decisions in this project's own workflow.
Use the product's selected framework for version-specific procedures; installing
these instructions does not change its baseline. For changes to this framework
checkout itself, use `{prefix}/AGENTS.md` and `{prefix}/docs/DEVELOPMENT.md`.
{POINTER_END}
"""
    if POINTER_MARK in existing:
        start = existing.index(POINTER_MARK)
        end = existing.find(POINTER_END, start)
        if end >= 0:
            end += len(POINTER_END)
        else:
            # The legacy generated block ended at this exact policy sentence.
            # Preserve all user text after it; refuse an unrecognized block.
            legacy = re.search(
                r"the traps no gate enforces\. Policy and delivery rules: `[^`]+/AGENTS\.md`\.",
                existing[start:],
            )
            if legacy is None:
                raise ValueError("Cannot identify the end of the legacy Mosaico pointer block")
            end = start + legacy.end()
        updated = existing[:start] + block.strip("\n") + existing[end:]
    else:
        updated = existing.rstrip("\n") + "\n" + block
    if updated == existing:
        return []
    path.write_text(updated, encoding="utf-8")
    return ["AGENTS.md"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "destination", type=Path, nargs="?", default=Path.cwd(),
        help="directory to wire up (default: current directory)",
    )
    parser.add_argument(
        "--agents", default="claude,cursor,agents-md",
        help="comma-separated: claude, cursor, agents-md (default: all)",
    )
    parser.add_argument(
        "--link-mode", choices=("symlink", "copy"), default="symlink",
        help="how to install Claude skills; use copy when the framework tree "
             "may move independently (default: symlink)",
    )
    args = parser.parse_args()

    destination = args.destination.resolve()
    if not destination.is_dir():
        print(f"destination is not a directory: {destination}", file=sys.stderr)
        return 2
    if destination == FRAMEWORK_ROOT:
        print("destination is the framework itself; it already has these files",
              file=sys.stderr)
        return 2

    wanted = {part.strip() for part in args.agents.split(",") if part.strip()}
    unknown = wanted - {"claude", "cursor", "agents-md"}
    if unknown:
        print(f"unknown agent(s): {', '.join(sorted(unknown))}", file=sys.stderr)
        return 2

    installed: list[str] = []
    try:
        if "claude" in wanted:
            installed += install_claude(destination, args.link_mode)
        if "cursor" in wanted:
            installed += install_cursor(destination)
        if "agents-md" in wanted:
            installed += install_agents_md(destination)
    except (OSError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 2

    print(f"framework: {FRAMEWORK_ROOT}")
    print(f"destination: {destination}")
    for item in installed:
        print(f"  installed {item}")
    if not installed:
        print("  nothing to do (already installed)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
