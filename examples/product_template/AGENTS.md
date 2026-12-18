# Mosaico product project

Maintain product-specific instructions here for every coding agent;
`CLAUDE.md` imports this file.

The shared framework is normally pinned at `third_party/mosaico-idea-sdk`.
Inspect its state before initializing a missing submodule. `MOSAICO_IDEA_SDK_ROOT`
locates that checkout. Follow its
`.agents/skills/coding-agent-workflow/references/development-rules.md` for shared
editing policy; select version-specific procedures from that same framework.
Product deployment decisions and commands belong here and in `README.md`.

Run product build/test commands from this project using its `README.md`.
Local development uses `MOSAICO_DEVELOPMENT_BUILD=ON` and reusable product
build directories. `product.json` selects the product's source and test inputs.

For memory changes follow the selected framework's `docs/SRAM-OPTIMIZATION.md`.
Explain every new internal allocation's size, lifetime and DMA/ISR/cache-off
requirement. Inspect final configuration and `build/memory-report.json`, retain
product budgets, and measure internal minimum/largest block separately from
PSRAM during the full product workload.
