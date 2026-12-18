#!/usr/bin/env python3
"""Check shared instruction imports, installation and preservation of user rules."""

from __future__ import annotations

from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

import install_agent_entrypoints as installer

SHARED_SKILL = installer.FRAMEWORK_ROOT / ".agents/skills/coding-agent-workflow"


def front_matter(path: Path) -> str | None:
    """Return a skill's front matter, which agents match a task against."""
    match = re.match(r"---\n(.*?)\n---\n", path.read_text(encoding="utf-8"), re.DOTALL)
    return match.group(1) if match else None


class AgentEntrypointTests(unittest.TestCase):
    def test_copy_installs_skills_and_shared_instructions_idempotently(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory)
            installed = installer.install_claude(destination, "copy")
            self.assertIn("AGENTS.md", installed)
            self.assertIn("CLAUDE.md", installed)
            self.assertEqual(
                set(installer.SKILLS) | {"idf-low-noise-build"},
                {p.name for p in (destination / ".claude/skills").iterdir()},
            )
            for folder in (destination / ".claude/skills").iterdir():
                self.assertFalse(folder.is_symlink())
                self.assertTrue((folder / "SKILL.md").is_file())
            # A shared skill arrives whole, not as the framework's pointer file.
            installed = destination / ".claude/skills/coding-agent-workflow"
            self.assertEqual(
                {p.relative_to(SHARED_SKILL) for p in SHARED_SKILL.rglob("*") if p.is_file()},
                {p.relative_to(installed) for p in installed.rglob("*") if p.is_file()},
            )
            self.assertEqual((SHARED_SKILL / "SKILL.md").read_text(),
                             (installed / "SKILL.md").read_text())
            self.assertEqual("@AGENTS.md\n", (destination / "CLAUDE.md").read_text())
            before = (destination / "AGENTS.md").read_text()
            self.assertEqual(1, before.count(installer.POINTER_MARK))
            self.assertEqual([], installer.install_cursor(destination))
            self.assertEqual([], installer.install_agents_md(destination))
            self.assertEqual([], installer.install_claude_memory(destination))
            self.assertEqual(before, (destination / "AGENTS.md").read_text())
            self.assertFalse((destination / ".cursor").exists())

    def test_cli_claude_only_installs_a_complete_shared_entry(self):
        with tempfile.TemporaryDirectory(prefix="mosaico agents ") as directory:
            destination = Path(directory)
            result = subprocess.run(
                [sys.executable, str(Path(installer.__file__)), str(destination),
                 "--agents", "claude"], text=True, capture_output=True,
            )
            self.assertEqual(0, result.returncode, result.stdout + result.stderr)
            self.assertTrue((destination / "AGENTS.md").is_file())
            self.assertEqual("@AGENTS.md\n", (destination / "CLAUDE.md").read_text())
            skill = destination / ".claude/skills/mosaico-new-product"
            self.assertTrue(skill.is_symlink())
            self.assertEqual(
                skill.resolve(),
                (installer.FRAMEWORK_ROOT / ".claude/skills/mosaico-new-product").resolve(),
            )
            shared = destination / ".claude/skills/coding-agent-workflow"
            self.assertTrue(shared.is_symlink())
            self.assertEqual(shared.resolve(), SHARED_SKILL.resolve())

    def test_framework_adapters_of_shared_skills_are_pointer_files(self):
        # A skill in .agents/skills gets a Claude adapter that only points to
        # it. The front matter is what Claude selects the skill by, so it must
        # not drift from the shared skill's.
        checked = []
        for shared in sorted((installer.FRAMEWORK_ROOT / ".agents/skills").glob("*/SKILL.md")):
            adapter = installer.FRAMEWORK_ROOT / ".claude/skills" / shared.parent.name
            if not (adapter.exists() or adapter.is_symlink()):
                continue
            pointer = adapter / "SKILL.md"
            with self.subTest(skill=adapter.name):
                for path in (adapter, pointer):
                    self.assertFalse(path.is_symlink(), f"release trees refuse links: {path}")
                self.assertIsNotNone(front_matter(shared))
                self.assertEqual(front_matter(shared), front_matter(pointer))
                links = re.findall(r"\]\(([^)\s]+)\)", pointer.read_text(encoding="utf-8"))
                self.assertIn(shared.resolve(), {(adapter / link).resolve() for link in links})
            checked.append(adapter.name)
        self.assertIn("coding-agent-workflow", checked)

    def test_framework_tree_has_no_symbolic_link_git_would_commit(self):
        # Both release materializers refuse a symbolic link in a committed
        # tree, which stops the framework release and every product release
        # pinned to that commit at their first step. Fail here instead.
        root = installer.FRAMEWORK_ROOT

        def git(*arguments):
            return subprocess.run(["git", "-C", str(root), *arguments],
                                  capture_output=True, text=True)

        if git("rev-parse", "--git-dir").returncode:
            self.skipTest("the framework is not a Git checkout")
        tracked = git("ls-files", "--stage", "-z")
        untracked = git("ls-files", "--others", "--exclude-standard", "-z")
        self.assertEqual(0, tracked.returncode, tracked.stderr)
        self.assertEqual(0, untracked.returncode, untracked.stderr)
        links = [entry.partition("\t")[2] for entry in tracked.stdout.split("\0")
                 if entry.startswith("120000 ")]
        links += [path for path in untracked.stdout.split("\0")
                  if path and (root / path).is_symlink()]
        self.assertEqual([], links, "commit a regular pointer file instead, "
                                    "or ignore a link that stays local")

    def test_cursor_only_uses_agents_and_preserves_project_text(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory)
            path = destination / "AGENTS.md"
            original = "# Product rules\n\nKeep the product-specific behavior.\n"
            path.write_text(original)
            self.assertEqual(["AGENTS.md"], installer.install_cursor(destination))
            self.assertTrue(path.read_text().startswith(original))
            self.assertIn(str(installer.FRAMEWORK_ROOT), path.read_text())
            self.assertEqual([], installer.install_cursor(destination))
            self.assertFalse((destination / ".cursor").exists())
            self.assertFalse((destination / "CLAUDE.md").exists())

    def test_claude_import_preserves_user_text_and_ignores_fenced_example(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory)
            path = destination / "CLAUDE.md"
            original = "# Existing notes\n\n```markdown\n@AGENTS.md\n```\n\nKeep this.\n"
            path.write_text(original)
            installer.install_claude_memory(destination)
            self.assertEqual("@AGENTS.md\n\n" + original, path.read_text())
            self.assertEqual([], installer.install_claude_memory(destination))
            path.write_text("# User notes\n\n@AGENTS.md\n\nKeep this.\n")
            self.assertEqual([], installer.install_claude_memory(destination))

    def test_claude_symlink_import_is_accepted_without_rewriting_target(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory)
            target = destination / "AGENTS.md"
            target.write_text("# Shared\n")
            alias = destination / "CLAUDE.md"
            alias.symlink_to("AGENTS.md")
            self.assertEqual([], installer.install_claude_memory(destination))
            self.assertEqual("# Shared\n", target.read_text())
            alias.unlink()
            other = destination / "other.md"
            other.write_text("# Independent rules\n")
            alias.symlink_to("other.md")
            with self.assertRaises(ValueError):
                installer.install_claude_memory(destination)
            self.assertEqual("# Independent rules\n", other.read_text())

    def test_agents_symlink_does_not_modify_another_project(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory) / "product"
            destination.mkdir()
            other = destination.parent / "shared.md"
            other.write_text("# Existing shared instructions\n")
            (destination / "AGENTS.md").symlink_to(other)
            with self.assertRaises(ValueError):
                installer.install_claude(destination, "copy")
            self.assertEqual("# Existing shared instructions\n", other.read_text())
            self.assertFalse((destination / "CLAUDE.md").exists())

    def test_cursor_removes_generated_stub_but_preserves_custom_rules(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory)
            rule = destination / ".cursor/rules/mosaico-workflows.mdc"
            rule.parent.mkdir(parents=True)
            generated = (
                "---\ndescription: ESP-Mosaico workflows\nalwaysApply: false\n---\n\n"
                "# Mosaico workflows\n\n"
                "Use `/old/framework/AGENTS.md` for task routing and shared project rules. Start with the\n"
                "change map in `/old/framework/docs/DEVELOPMENT.md`; open the procedure for the current task.\n"
            )
            rule.write_text(generated)
            installer.install_cursor(destination)
            self.assertFalse(rule.exists())
            self.assertTrue((destination / "AGENTS.md").is_file())
            custom = generated + "\n## Product-specific override\nKeep this rule.\n"
            rule.write_text(custom)
            installer.install_cursor(destination)
            self.assertEqual(custom, rule.read_text())


if __name__ == "__main__":
    unittest.main()
