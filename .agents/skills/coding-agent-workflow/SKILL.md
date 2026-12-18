---
name: coding-agent-workflow
description: Reduce coding-agent costs by pruning redundant instructions, obsolete tests, generated clutter, and wasteful checks. Use for workflow or project cleanup, not routine feature edits.
---

# Coding-agent workflow

Reduce recurring context and execution costs while preserving live behavior,
useful regression coverage and the user's work. Optimize the requested scope.

## Choose the scope

- For a named slowdown, inspect its owner and fix that path. Reuse instructions,
  logs and check results already available; expand only on concrete evidence.
- For project cleanup, cover instructions, tests and generated artifacts in the
  named repository. Read [project cleanup](references/project-cleanup.md).
  A single quick fix does not complete a request covering several categories.
- For requested consumer synchronization, read
  [consumer synchronization](references/framework-consumers.md).
- [Shared development rules](references/development-rules.md) own editing policy.
  Read them only as required by the project or when changing that policy.

## Work with bounded evidence

1. Establish Git state and a compact inventory of the requested area. List names,
   counts and sizes before opening contents. For cleanup, use the read-only
   `scripts/inventory.py REPO [--scope RELPATH]` if existing tooling does not
   already provide that summary. It finds candidates, not proof of obsolescence.
2. Trace each candidate's purpose, producers and consumers. Delete or consolidate
   proven obsolete material within scope, including tests and their registrations
   or exclusive fixtures. Preserve useful contracts and uncertain user work.
   Excluding clutter from search alone does not complete a deletion request.
3. Prevent recurrence at the producer: reuse test routing and active build caches,
   put disposable output in temporary or existing ignored directories, and keep
   it out of searches, fixtures and packages. Avoid new permanent audit artifacts.
4. Verify affected behavior and references with the smallest existing checks.
   Run expensive checks after edits settle. Inspect a failure before retrying;
   do not rerun passed checks without changed inputs or add tests that merely
   repeat implementation text. Instruction-only edits need no firmware build.
5. For cleanup, recheck the same scope for stale registrations, broken references
   and regenerated debris. Finish when all requested categories are accounted
   for, with remaining candidates explicitly retained or unresolved.

Keep tool output bounded: use owning paths, file lists and focused excerpts;
save only long outputs that need later inspection. Never dump the whole tree,
read every reference, or scan sibling repositories as invocation overhead.
Report actual deletions/consolidations, retained limits and checks briefly.
Separate disk/file reductions from context/output reductions; claim token or
time savings only from comparable measured usage, including optimization cost.
