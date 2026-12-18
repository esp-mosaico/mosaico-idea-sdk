---
name: mosaico-product-development
description: Create or migrate ESP-IDF products on Mosaico IDEA SDK, integrate product services, or review ownership across product and framework modules. For contained existing-route edits or routine builds, use the task-specific entry point in AGENTS.md.
---

# Mosaico product development

The framework root contains `cmake/mosaico_baseline.cmake` and
`tools/validate_product_manifest.py`. The product root contains `product.json`.
Resolve both from the user's project and its declared baseline; preserve other
working-tree changes. Framework-relative references below start at that root.

## Select the work

| Work | Procedure or contract |
| --- | --- |
| Existing product change | `docs/DEVELOPMENT.md` change map and the owning module |
| Create a product | `.claude/skills/mosaico-new-product/SKILL.md` |
| Import or migrate a product | `docs/PRODUCT-MIGRATION-480.md`, with evidence in the product's `MIGRATION.md` |
| Product lifecycle, services and public APIs | `docs/PRODUCT-FRAMEWORK.md` |
| Shared implementation and threading | `docs/ARCHITECTURE.md` |
| Build setup, fonts, animations or external baseline | `examples/product_template/README.md` |
| Versioned release | `docs/RELEASE-POLICY.md` and `.claude/skills/mosaico-product-release/SKILL.md` |
| Operate hardware | `docs/recovery-first-workflow.md` |

Read the sections needed by the change. `docs/FIELD-NOTES.md` provides focused
pitfalls; a contained fix does not require a migration audit.

## Choose the owner

| Concern | Owner |
| --- | --- |
| Product views, models, providers, settings and business policy | Product |
| System gestures, navigation shell, panel, HUD and global voice UI | `mosaico_core` |
| Hardware services, audio focus, network, sensing and persistence | `mosaico_board` |
| Gateway status and recovery handoff | `mosaico_iris` |
| Portable model / firmware provider / host fixture | Product `common_sources` / `firmware_sources` / `simulator_sources` |

Use public product descriptors and board services for integration. Identify a
missing shared capability before extending its API; keep domain semantics in
the product. Product tasks publish snapshots or copied events, and serialized
product callbacks run on the runtime's task (GSP's render task). The UI is
ESP-GSP only. ABI v3 composes one product fragment per mode with the shared
system scene; generated typed helpers expose only product bindings. Use
`tools/gsp_runtime_preview.py --product PRODUCT_DIR` to run the same product
scene and portable callbacks as firmware.
Teardown, audio-stream
close, network leases and MCP callbacks follow the lifecycle contracts in
`docs/PRODUCT-FRAMEWORK.md`.

For UI imports, inventory the changed screens, transitions, data and assets.
Normalize copy/layout with `tools/import_product_content.py` in a staging
directory and review the diff before replacing product content. The manifest
and generated contract tables own labels, geometry, source lists and budgets.
New projects use the generator; existing projects use the migration procedure.

Use `docs/VOICE-XIAOZHI.md` for the active voice protocol. Product data starts
from product/network lifecycle; user-facing cues and audio focus use board and
runtime services.

## Build and verify

Local builds use `MOSAICO_DEVELOPMENT_BUILD=ON` and persistent application /
simulator directories. Use commands in the template README, with the product's
manifest-selected flow and checks for the affected behavior. Joint development
uses `--development-external` and `MOSAICO_DEVELOPMENT_EXTERNAL_SDK=ON`;
its configuration is separate from a release source pin.

During a baseline upgrade, compare the selected scaffold/contract revisions,
migrate affected scaffold files, and update the product's reviewed gitlink and
lock together. Release validation uses the isolated gate and retained artifacts
specified by the release procedure. Compatibility checks belong to an upgrade
or release, rather than every local edit.

Report the changed owner, checks performed and evidence still required for the
changed behavior. Hardware duration and interaction coverage follow the
product's acceptance requirements and the risk being investigated.
