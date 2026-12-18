# Shared development rules

Each project's `AGENTS.md` owns local context; its workflow owns commands and
deployment choices. User scope and authorization take precedence over defaults.

- Preserve unrelated work and inspect a framework checkout before baseline
  operations. Dirty or mismatched state does not authorize a reset or upgrade;
  workflow cleanup alone does not change firmware or submodule baselines.
- Start in the owning source. Exclude build trees, generated fonts, dependencies,
  old logs and unrelated worktrees from routine searches. Read relevant sections
  once; prefer the project-routed skill over an identical installed copy. Reuse
  handoff findings and passed results until inputs or needed facts change.
- Keep required change notes in an existing `CHANGELOG.md` / `Unreleased`; read
  only that section. Local review needs no version bump, commit, release gate
  or hardware acceptance unless that delivery is in scope.
- Reuse a stable build directory per source/toolchain/profile. Check cached
  roots and reconfigure changed inputs. Use clean builds for releases or a
  diagnosed cache problem. Remove a retired cache only after identifying its
  owner and checking that no active run or required evidence depends on it.
- Choose the smallest existing check for changed behavior and relevant failure
  modes. Selected test commands must fail on zero matches. Widen for contracts
  crossing modules, public APIs/configuration or evidence outside the owner;
  do not stack focused, product-wide and full-suite checks for the same edit.
- Documentation and host-only tooling edits need no firmware build. Settle
  source/test edits with focused feedback before expensive checks; compile
  affected native code incrementally, repeating only after relevant changes.
- Keep short output inline; put long diagnostics in an existing ignored run
  directory when needed. Retain useful failure evidence, remove disposable
  successful-run output and preserve failing exit codes in summaries.
  For unrelated failures, inspect the assertion and baseline once, report scope,
  and avoid broad reruns or changing goldens to conceal the failure.
- When cleanup is requested, remove proven obsolete tests, registrations and
  disposable artifacts within scope; fix their producers and search exposure.
  Adding ignore rules alone does not complete deletion. Keep unique regression
  coverage and uncertain user work; name unresolved candidates before stopping.
- Bound diff output: start large changes with `git diff --stat`, then inspect
  paths. If output truncates, narrow the next query instead of repeating it.
- For UI changes, establish committed/working baselines and preserve routes.
  Use selected simulator flows first. Capture animations after compilation,
  serialize screenshot flows and compare an isolated timing failure with the
  baseline before retrying; do not weaken thresholds to hide failures.
- Report checks actually run, distinguishing host/simulator from hardware
  evidence and listing relevant outstanding checks. A status or commit request
  alone does not require repeating verification. Stop when the requested scope
  is complete and affected checks pass.

## ESP-IDF projects

- Use native ESP-IDF C/C++ with clear module boundaries. Preserve public APIs
  unless the task needs migration. Keep comments and commit messages in English.
- Review affected CMake, manifests, locks, sdkconfig defaults and partitions.
  Drivers cover init, errors, deinit and thread safety; show pin assignments.
  Large dependencies need approval.
- Keep product behavior in products and shared runtime/board behavior in the
  selected framework. Use public headers rather than copied private components.
- If firmware cannot be built, name compile risks and remaining hardware checks.
  Host/simulator success alone does not prove device behavior.
