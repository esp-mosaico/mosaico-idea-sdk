# Product development field notes

Current pitfalls that are easy to miss in product code. Read the relevant
section for a local change; use the full list during creation or migration.
Source contracts and current validation results take precedence over historical
measurements. Release procedures live in `RELEASE-POLICY.md`; device operations
live in `recovery-first-workflow.md`.

## 1. Display and rendering (RGB565, CO5300, 480×480)

- Use `components/mosaico_pixel/include/mosaico_pixel.h` for RGB565 packing
  and blending. Dither smooth ramps; round moving antialiased edges to avoid
  screen-space Bayer shimmer. Choose at each render call site. The native
  `pixel_properties` test checks the shared primitives, not artwork choices.
- GSP's presenter composes each frame into one of two TE compose buffers and
  pushes it on a TE edge; a full-screen frame takes longer to transfer than
  one TE period, so a page drag runs at two refresh periods per frame. See
  `ARCHITECTURE.md` / Display transport.
- Use the [hardware performance procedure](PERFORMANCE-BASELINE.md) to
  measure the product's real rendering load and preserve contention windows.
- Budget all simultaneously resident canvases, images and snapshots.
  A 480×480 RGB565 canvas costs 460,800 bytes. Shared arenas require explicit
  ownership across previews and transitions; size them from actual peak use.

## 2. Fonts and text

- `lv_font_conv` (the pinned rasteriser) names a font after its output file,
  and the glyph store file keeps that name. Rename a tier together with its
  regenerated store file and use sites. The font manifest verifier checks
  output names.
- A font filename does not identify its bytes. Check the manifest's source
  SHA-256 before regeneration; different Source Han Sans files share a name.
  Current baseline tiers, sources and commands are in
  `components/mosaico_fonts/FONT-SOURCE.md` (relative to the framework root).
- If a product declares fonts, an edit to any hashed input, including
  `product.json`, requires regenerating its font manifest. Updating recorded
  hashes alone is not validation. The release font gate detects drift.
- Tabular tiers are numeric subsets. The UI coverage gate checks the union
  charset and cannot prove each label uses a suitable tier. Use a text tier
  for wire values such as host names or serials. Verify numeric formatters
  against the actual tier subset, including minus signs and placeholders.

## 3. Kconfig and sdkconfig

- Generic allocations below 256 bytes stay internal. Include runtime images
  and text in PSRAM budgets, then measure heap/stack minima with audio and
  network active. Use explicit capabilities for large
  product allocations. Do not change the process-wide allocation policy around
  a product callback.
- ESP-IDF warns and drops unknown configuration symbols; undefined C macros
  evaluate to zero in `#if`. Check the target Kconfig before adding a guard.
  `tools/verify_sdkconfig.py` covers
  the framework's symbol/configuration contracts.
- Defaults do not overwrite an existing generated `sdkconfig`. Reconfigure
  and inspect the effective configuration when changing build inputs; do not
  copy another product's generated configuration.
- Task names use `CONFIG_FREERTOS_MAX_TASK_NAME_LEN - 1` visible characters.
  NVS namespaces have a separate 15-character limit; oversized namespaces are
  invalid, not silently truncated. Keep persisted names stable.
- A weak undefined symbol does not pull an implementation from a static
  archive. Use a strong reference for required product modules so missing
  implementations fail at link time; verify optional features in the ELF.

## 4. Persistence and wire formats

- Persisted magic values, container markers, asset ordering and wire headers
  are compatibility contracts. Renaming C symbols does not authorize changing
  stored bytes. `sim/test_state_store.c` checks the persisted literals.
- Provisioning copy may live in compressed flash assets. Regenerate the asset
  and update its declared resource estimate when its content changes.
- Preserve NVS on initialization errors. Explicit reset and schema migration
  follow the procedures in `DEVELOPMENT.md`, not an automatic erase-and-retry.

## 5. Release engineering

- Follow `RELEASE-POLICY.md` and the product release skill. A local review
  handoff keeps pending `Unreleased` notes; finalized releases synchronize
  versions, font inputs, locks and committed baseline provenance.
- Component manifest changes can invalidate multiple `dependencies.lock`
  files. Review root and template locks, plus the downstream product lock
  when that product adopts a new baseline.
- When removing or renaming a build target, update scripts and required
  artifacts together. Negative source checks need a positive control so a
  renamed search pattern cannot silently stop enforcing its contract.
- Binary comparison is supplementary evidence. Compiler layout, debug data
  and build metadata can change during a behavior-preserving refactor; neither
  a byte difference nor a source-only comparison establishes equivalence.
  Run checks for the affected behavior and record the build inputs.

## 6. Bench workflow (ESP-Iris Gateway and retained recovery)

Follow `recovery-first-workflow.md` for commands and acceptance. Gateway owns
routine USB operations; Device ID establishes identity and Boot ID distinguishes
boots. Unknown operation outcomes require status evidence before a retry.
An application update writes only `ota_0`; partition-table and resource changes
(model, font, product assets) go through a System Update
(`mosaico.py iris system-update`). The Recovery cannot restore an overwritten
single-slot application without reinstalling the saved known-good image.

A TLS failure or performance transient is evidence to investigate on the
current image and network. An old product's bench report does not establish
that today's failure is harmless or unrelated to the change.

## 7. Simulator

Run the flow selected by `product.json` / `tests.simulator.flow`. Unselected
flows can be stale and do not define current acceptance. The selected flow's
mode/style references are checked against the manifest.

Simulator state (`mosaico_sim_state.bin`, `mosaico_sim_prov.flag`) belongs in
isolated run directories. Stray persistence files can change provisioning
behavior; do not commit them or reuse them as deterministic fixtures.
