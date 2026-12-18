---
name: mosaico-new-product
description: Scaffold a new product on the Mosaico IDEA SDK — run the generator, pin the framework submodule, get to a first firmware build and passing simulator flow. Use when the user asks to create/start a new product ("新建一个产品", "start a new product on the framework").
---

# New Mosaico product

Read `docs/FIELD-NOTES.md` for product pitfalls. The architecture playbook is
`.agents/skills/mosaico-product-development/SKILL.md`; this skill only gets a
new product from zero to first green build.

Ask the user for: product **id** (lowercase kebab-case), **Chinese name**,
**English name**, and where the product directory should live. Version
defaults to `1.0.0`.

## 1. Scaffold

Run from the framework repository root:

    python3 tools/new_mosaico_product.py \
      --id <id> --name-zh <中文名> --name-en <English Name> \
      --version 1.0.0 --output <path>/<id>

The generator emits scaffold revision 5 with compatibility
`>=0.9.0`, the retained esp-mosaico-utils Recovery layout and one
application build. The generator
prints a `BASELINE PIN` block; follow its reviewed revision:

    cd <path>/<id> && git init -q && git add -A && git commit -m "scaffold: <id> from product template"
    git submodule add <BASELINE_GIT_URL> third_party/mosaico-idea-sdk
    git -C third_party/mosaico-idea-sdk checkout --detach <REVIEWED_COMMIT>
    git add .gitmodules third_party/mosaico-idea-sdk
    python3 third_party/mosaico-idea-sdk/tools/verify_product_baseline.py .

The reviewed commit should normally be the framework's latest release tag.

## 2. First firmware build

    RUNNER=third_party/mosaico-idea-sdk/skills/idf-low-noise-build/scripts/idf_low_noise_build.py
    python3 "$RUNNER" --project . build

ESP-IDF must be exported first. If configure fails at the manifest gate, the
error names the exact `product.json` key. The low-noise runner retains complete
logs under `.codex-runs/`.

## 3. Run the product simulator

ABI v3 composes the manifest's `ui.gsp.fragments`, one per mode, with shared
system chrome. Product identifiers are namespaced and typed helpers expose
only product bindings. Both firmware and the real PC runtime compile these
fragments and the manifest-selected portable sources:

    python3 third_party/mosaico-idea-sdk/tools/gsp_runtime_preview.py --product .

The simulator selects `adapter.simulator_sources` for host providers. Keep
hardware access in `adapter.firmware_sources`, and portable behavior in
`adapter.common_sources`. Run the generated project's `tests/sim` as described
in its README, then verify native product actions, Home navigation, system
overlays and restored state in the GSP runtime.

## 4. Provision and verify hardware

Use `/mosaico-flash-verify`. First deployment provisions the board once with
the framework's `tools/migrate_to_utils_recovery.py` in ROM download mode: it
preserves NVS and writes the pinned esp-mosaico-utils Recovery, the resource
images and the partition table from `build/`. Later application updates use
`python3 mosaico.py iris app-update`. Routine logs, status, restart, screen and
crash evidence stay in the ESP-Iris Gateway, never a concurrent raw serial
monitor.

## 5. Fonts — only when the product declares any

The template ships `fonts/` scaffolding but no manifest; the font contract
becomes mandatory the moment a glyph store file (`fonts/glyphs/*.mgf`) or
`fonts/font_manifest.json` exists. When that happens, use `/mosaico-font-regen` — and read its OTF
pinning warning first (two different fonts share one filename).
