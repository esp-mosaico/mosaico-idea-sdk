# Mosaico IDEA SDK

ESP-IDF on ESP32-S31. Follow the [shared development rules](.agents/skills/coding-agent-workflow/references/development-rules.md).

Start with `python3 tools/check_dev.py --files PATH... --list` for task-owned
files. For an unmapped file, choose the affected check from the
[change map](docs/DEVELOPMENT.md#change-map). Reuse active build and preview
sessions. Search the owning module first; dependencies, old runs and sibling
products need explicit scope.

| Task | Entry point |
| --- | --- |
| Reduce workflow or repository clutter | `.agents/skills/coding-agent-workflow/SKILL.md` |
| UI behavior | `tools/gsp_runtime_preview.py`, [GSP gates](parity/README.md) |
| ESP-IDF build | `skills/idf-low-noise-build/SKILL.md` |
| Create or migrate a product | `.agents/skills/mosaico-product-development/SKILL.md` |
| Device or Recovery | [Device workflow](docs/recovery-first-workflow.md) |
| Fonts | [Font sources](components/mosaico_fonts/FONT-SOURCE.md) |
| Release | [Release policy](docs/RELEASE-POLICY.md) |

The BSP bundle and esp-mosaico-utils gitlink under `third_party/` are pinned.
Vendor edits require a matching `mosaico.patch` ([vendor workflow](vendor/README.md)).
ESP-Iris Gateway owns routine USB operations.
