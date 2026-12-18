# Shared coding-agent instructions

Maintain common editing policy in the [shared development rules](../.agents/skills/coding-agent-workflow/references/development-rules.md).
The root [AGENTS.md](../AGENTS.md) owns framework routing. Each product's
`AGENTS.md` owns its local context and points to its local build/test workflow.

| Agent | Entry point | Content to maintain |
| --- | --- | --- |
| Codex | `AGENTS.md` | Shared instructions |
| Cursor | `AGENTS.md` | The same shared instructions |
| Claude Code | `CLAUDE.md` containing `@AGENTS.md` | No separate rule copy |

[Cursor supports AGENTS.md directly](https://cursor.com/docs/rules#agentsmd).
[Claude Code supports importing it](https://code.claude.com/docs/en/memory#agentsmd).
The one-line import follows the current `AGENTS.md` without regeneration or
symlink requirements. Task-specific skills remain conditional procedures;
they are shared across agents rather than copies of the project rules.

## Install in an existing project

```sh
python3 <framework>/tools/install_agent_entrypoints.py <project>
```

The installer:

- adds or updates one framework pointer block in the project's `AGENTS.md`;
- creates `CLAUDE.md` with `@AGENTS.md` and installs shared Claude skill links;
- uses that same `AGENTS.md` for Cursor and removes recognized generated MDC
  routing stubs; custom rules and existing user instructions are preserved.

`--agents claude,cursor,agents-md` selects adapters. Installing either Claude
or Cursor alone also installs the shared AGENTS pointer. `--link-mode copy`
affects optional skill files; the instructions remain an import, not a copy.
Installed skill links are local to a checkout: release trees refuse symbolic
links, so leave them uncommitted, or install with `--link-mode copy` when the
project commits its skills.
Re-running refreshes the managed block while preserving surrounding text.

For an older baseline or a product with a different deployment contract, apply
the [workflow optimization skill](../.agents/skills/coding-agent-workflow/SKILL.md)
and install only the applicable skills. Shared editing rules do not select
firmware commands, update submodules, or override product deployment decisions.
Workspace links require the referenced framework directory to remain available.
The skill can also be linked into `~/.codex/skills/coding-agent-workflow` for
reuse in other repositories; keep this repository as its single maintained copy.

Existing custom Claude/Cursor rules remain their owners' content. New rules
shared by agents belong in `AGENTS.md`; avoid adding them to compatibility
entry points. Review custom rules deliberately when migrating an older project.

## New products

The [product generator](../tools/new_mosaico_product.py) copies `AGENTS.md` and
the one-line `CLAUDE.md` from the template. No Cursor MDC file is needed. After
pinning the framework submodule, install optional Claude skills with:

```sh
python3 third_party/mosaico-idea-sdk/tools/install_agent_entrypoints.py . --agents claude
```

The framework's task routing stays in its `AGENTS.md`; product instructions
carry only their local context. Read [template setup](../examples/product_template/README.md)
for baseline pinning and build configuration.

## Verify

Check that `CLAUDE.md` imports the adjacent `AGENTS.md`, and that the framework
pointer in `AGENTS.md` resolves. Claude's `/context` lists loaded memory files.
Reload the project/session if it has not picked up changed instructions.
