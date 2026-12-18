# Project cleanup

Use when cleanup of an engineering project, tests or generated clutter is in
scope. Inspect metadata broadly within that scope, then read candidate contents
selectively. Do not turn every workflow tweak into this procedure.

## Inventory and decisions

Use the project's existing inventory or run this skill's helper:

```sh
python3 /path/to/coding-agent-workflow/scripts/inventory.py /path/to/repo --scope relative/area
```

Omit `--scope` only when the whole repository is in scope. The helper reads Git
path lists and file metadata, requesting compact ignored directory entries. It
does not read file contents, recursively size ignored trees, follow file symlinks
or delete anything. Its counts describe paths, not collected tests or unused files. Names
such as `build`, `output` and `tmp` are inspection hints, not deletion permission.

For each candidate group, establish its owner/producer, active consumers and the
evidence for keeping, merging or deleting it. Keep this reasoning in working
context or the existing change note; no new report file is required. Missing
literal references, old timestamps and ignore status alone do not prove disuse.
Inspect only relevant baseline/history when current source cannot settle a claim.

## Instructions and search surfaces

- Keep one source per contract. Retain unique local rules; merge duplicate
  instructions and remove superseded entry files after updating adapters and
  inbound links. Keep task procedures conditional and commands with their owner.
- Keep the normal agent entry short. Move substantial conditional detail behind
  a specific trigger; remove obsolete guidance rather than relocating all of it.
  Check that actual tool commands use the narrowed paths or exclusions.
- Adding `.gitignore` does not remove tracked files or control every search.
  Tools vary in handling `.ignore`/`.rgignore`; check the normal search command's
  visible file set instead of assuming a new ignore rule works.
- Keep useful release history outside default reads. For Mosaico, use regular
  pointer files or untracked local links: release trees reject tracked symlinks.

## Retire tests by the contract they protect

| Decision | Evidence |
| --- | --- |
| Keep | A live behavior, failure mode, hardware/build constraint or public contract would lose its only effective check. |
| Merge | Cases exercise the same contract and failure mode; the retained check preserves their unique assertions and isolation. |
| Delete | Retired behavior has no supported consumer, or a replacement covers the same failure with equal or better sensitivity. Remove exclusive fixtures too. |
| Inspect first | Assertions only echo implementation text, duplicate source logic, or enforce incidental names/layout. Determine whether they protect a real constraint before deletion. |

Ask what plausible regression makes a test fail. Static checks can protect real
ABI, memory, linker, packaging or hardware contracts; being a source scan is not
enough reason to remove one. A useful old regression does not expire with age.

Before deleting a test, check discovery as well as callers: runner maps, CMake/
CTest, CI, filename conventions, parametrization, linker registration and dynamic
loading as applicable. A test need not have a literal caller to run. Update its
registrations, docs and exclusively used data in the same change. Preserve shared
fixtures and useful integration/release coverage; avoid replacing focused tests
with one expensive omnibus check. Add new tests only for a meaningful uncovered
behavior, not to replace every removed file or mirror rewritten instructions.

## Remove disposable artifacts and fix their producers

- Identify what produces an artifact, whether anything still consumes it, and
  how it can be regenerated. Remove verified disposable scratch files, stale run
  output and redundant generated copies within the authorized cleanup scope.
  Tracked, untracked and ignored states are evidence to inspect, not usefulness
  classifications. Preserve unrelated edits and uncertain user-created results.
- Keep the active incremental cache for each source/toolchain/profile. Remove
  retired caches only after identifying their owner and ensuring no active run
  or required evidence depends on them. Do not perform a blanket clean that
  trades file reduction for repeated full builds.
- Fix the generator/runner too: temporary output uses temporary directories;
  reusable output has a stable ignored home and a bounded retention policy when
  runs accumulate. Exclude it from fixture copies, packaging and routine search.
  Preserve required final deliverables and source assets.
- Keep short command results inline. Save large diagnostic output only when
  needed; retain useful failure evidence and remove verified disposable output
  from successful task runs. Do not create backup copies inside the source tree.

## Verify closure and cost

1. Review scoped deletions and search relevant registrations/imports/docs for
   removed paths or symbols. Use explicit paths and `--no-ignore` only for likely
   consumers hidden by normal search rules. Do not dump dependencies or history.
2. Check test collection/routing for the affected area and run the smallest
   retained behavioral checks. Selected commands must fail on zero matches.
   Keep failure exit codes through summaries; if changing timeout handling,
   terminate child process groups too. Documentation cleanup needs link/adapter
   validation; native changes need relevant compilation and hardware follow-up.
3. Recheck the same compact inventory and affected producer paths once after
   verification. Account for remaining candidates and newly generated debris.
   An incomplete scan or unresolved consumer must be reported as a limit, not
   described as a completely clean project. There is no deletion quota.
4. Report actual deleted/merged groups, retained exceptions and checks. Separate
   disk bytes, searchable file/output bytes, elapsed time and measured tokens.
   Large binary deletion alone does not demonstrate lower context cost. Compare
   the same representative command/source/cache state if timing is needed; use
   available run usage for token claims and include this optimization's overhead.

## Design references

These informed the workflow; they are background, not per-invocation reading:

- [OpenAI skill-creator](https://github.com/openai/codex/blob/main/codex-rs/skills/src/assets/samples/skill-creator/SKILL.md): concise routing and selective references.
- [Context optimization](https://github.com/muratcankoylan/Agent-Skills-for-Context-Engineering/blob/main/skills/context-optimization/SKILL.md): reduce verbose observations and account for optimization overhead.
- [Refactor cleaner](https://github.com/affaan-m/everything-claude-code/blob/main/agents/refactor-cleaner.md): verify consumers before removing or consolidating code.
- [Anthropic skill-creator](https://github.com/anthropics/skills/blob/main/skills/skill-creator/SKILL.md): evaluate observable task outcomes alongside time and usage.
