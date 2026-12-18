# Synchronize framework consumer workflows

Use only for requested work across framework consumers. Stay within the named
projects; when discovery is requested, find real consumers from manifests and
submodules rather than treating other framework worktrees as products.

1. Inspect each consumer's local rules, selected framework and Git state before
   changes. Resolve actual variables, paths and CLI flags from local source/help.
   Report missing prerequisites; do not silently substitute another framework.
2. Keep editing policy in `development-rules.md`, referenced by product
   `AGENTS.md` files. Preserve local constraints. Keep commands, test mappings,
   persistent caches and conditional procedures in the project's own workflow.
3. Separate policy synchronization from firmware baseline selection, submodule
   updates and API/layout migrations. Apply version-specific commands and
   hardware procedures from the product's selected framework.
4. Review `tools/install_agent_entrypoints.py` and local customizations before
   using the framework installer for compatible projects. Install only relevant
   adapters/skills; preserve customized skills. The installer does not clean
   obsolete prose outside its managed block, so inspect affected README guidance.
5. Check imports, links, removed-document references and changed tool behavior;
   use a relevant host check when useful. Confirm unrelated firmware inputs and
   baseline state are unchanged. Report applied projects, checks and blockers.

When project cleanup is requested too, apply the
[cleanup criteria](project-cleanup.md) in each named project. Updating shared
instruction pointers alone does not retire its obsolete tests or run artifacts.
