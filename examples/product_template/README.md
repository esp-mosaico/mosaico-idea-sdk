# Mosaico product template

This project owns product content only. Display, touch, gestures, settings,
provisioning, persistence, audio and board integration come from the selected
Mosaico IDEA SDK checkout, conventionally pinned at the stable
submodule path `third_party/mosaico-idea-sdk`. `product_descriptor_get()` is the
versioned ABI v3 entry point; the content-adapter getter remains available to
framework tools. The manifest is also the source of truth for the adapter
source, additional product modules, include paths, ESP-IDF dependencies and
both getters used by firmware and the host tests.

The framework's UI is ESP-GSP only (see `docs/GSP-UI-ARCHITECTURE.md`).
The template keeps its product definition - modes, styles, themes, copy,
callbacks and board services. Its single Home mode owns `ui/home.json`. The scene linker composes one
product fragment per manifest mode beneath shared chrome, prefixes product
objects and bindings, and generates typed helpers in `mosaico_system_product.h`.
A tap toggles the scene's action counter between 0 and 1, queues its validated four-byte state for asynchronous NVS persistence, and shows the localized style toast. On the device, the board restores the state before `on_start`; the callback displays the restored counter without resetting it.
Firmware and the real PC runtime compile the same scene and portable callbacks.

The checked-in host tests compile the real adapter and generated manifest
contract, then exercise localized taps, action-key lifecycle and descriptor
drift. Run them from this product directory:

```sh
cmake -S tests/sim -B build-host
cmake --build build-host
ctest --test-dir build-host --output-on-failure --no-tests=error
```

For a joint-development checkout, add
`-DMOSAICO_IDEA_SDK_ROOT=/absolute/path/to/mosaico-idea-sdk` to configure.
These tests cover the portable callbacks; product scene rendering and physical
board services need their respective simulator and hardware checks.

The `mosaico_*` APIs, `MOSAICO_*` build variables and
`third_party/mosaico-idea-sdk` path are the framework's stable integration
namespace. Keep them unchanged in product code and build files.

This is scaffold revision 5 for the ESP-IDF 6.2 product framework and requires
Mosaico IDEA SDK matching `>=0.9.0`; its entry manifest remains
compatible with IDF 6.1, while the complete locked board/task/wake dependency
graph and `Environment` contract require IDF 6.2. Its contract revision is 1
and adapter ABI is 3. Scaffold 5 moves products onto the esp-mosaico-utils
Recovery and the `mosaico-retained-test-2m-v2` layout. It is a breaking
build, layout and device migration: an older product migrates all
baseline-owned CMake, sdkconfig, partition, dependency and entry-glue files
with its exact baseline gitlink, and each board is migrated once (see
`MIGRATION.md`). Updating only the gitlink or compatibility string is invalid.

Use the checked-in `MIGRATION.md` as this product's evidence ledger and read
`third_party/mosaico-idea-sdk/docs/PRODUCT-MIGRATION-480.md` before translating an
existing product. The ledger is copied into every generated project so layout,
ownership, font, voice/MCP, simulator and hardware/release decisions stay with
the product.

Framework 8.1 also supplies a system countdown, saved reminders and default
XiaoZhi timer/reminder tools. Product MCP hooks are optional. Use the public
`mosaico_scheduler.h` API; see the selected framework
`docs/SCHEDULING.md` and `docs/UPGRADING-8.1.md`.
The template estimates 260 KiB of static internal RAM and budgets 272 KiB,
including the default system services. Keep the link-time budget check active
and measure again when adding product services or changing the toolchain.

## Retained recovery and routine device operations

Normal firmware runs from `main_app` (subtype `ota_0`). The `vibe_mode` (`app/test`) partition keeps
the esp-mosaico-utils Recovery, a reviewed prebuilt image pinned through the
framework's `third_party/esp-mosaico-utils` submodule, together with ESP-Iris
and the `mosaico.py` tooling. Every configure checks the application against
the Recovery's contract. ESP-Iris starts only after the Mosaico board and live
GSP screen are ready, so ESP-Iris is the routine interface for device status,
logs, screenshots, coredumps, restart and Recovery.

Use one application build directory:

```sh
source ~/.cache/mosaico/esp-idf-188e3e55bb20/export.sh
FW=third_party/mosaico-idea-sdk
python3 "$FW/skills/idf-low-noise-build/scripts/idf_low_noise_build.py" \
  --project . build -D MOSAICO_DEVELOPMENT_BUILD=ON
```

A healthy application is accepted after the configured health delay (3 seconds
by default). Device commands, first provisioning and rollback diagnostics are
in the framework's `docs/recovery-first-workflow.md`.

Scaffold 5 reserves these fixed 16 MiB regions. The first five belong to the
Recovery and must match its partition table exactly:

| Partition | Offset | Size | Purpose |
| --- | ---: | ---: | --- |
| `otadata` | `0x9000` | `0x2000` | Boot selection and rollback state |
| `phy_init` | `0xb000` | `0x1000` | PHY initialization data |
| `sysmeta` | `0xc000` | `0x14000` | ESP-Iris state shared with the Recovery |
| `vibe_mode` | `0x20000` | `0x1c0000` | Retained esp-mosaico-utils Recovery |
| `coredump` | `0x1e0000` | `0x20000` | Retained crash evidence |
| `nvs` | `0x200000` | `0x10000` | Persistent settings and identity |
| `ota_0` | `0x210000` | `0x700000` | Normal product firmware (7 MiB budget) |
| `model` | `0x910000` | `0x60000` | Model data (one wake-word model) |
| `font` | `0x970000` | `0x3a0000` | Baseline/product font data |
| `product_assets` | `0xd10000` | `0x2f0000` | Manifest-packaged product assets |

Install code changes with `python3 mosaico.py iris app-update` from the
framework checkout, and partition-table or resource changes with
`python3 mosaico.py iris system-update`. The Recovery takes at most four
components per System Update, so at most two resource images travel with the
table and the application. Provision a blank board, or migrate one from
scaffold 3, once with the framework's `tools/migrate_to_utils_recovery.py`.
Do not run the application's `idf.py flash`: IDF would write the application
over the Recovery. The scaffold's project-level `idf_ext.py` refuses IDF
application/partition flash, erase, DFU, UF2, eFuse-write, `merge-bin` and
`mosaico-flash` (the earlier BSP bundle's USB flash action) before dependency
expansion. Its generated Ninja
graph independently refuses the equivalent targets. Do not bypass either guard
with an external raw flasher.

After an update, verify the same Device ID returns with a new Boot ID, the
intended version runs from `ota_0`, and the image is accepted only after the
configured health delay. With one normal slot, an unaccepted image falls back
to the Recovery; reinstall a saved known-good image with `iris app-update`.
Exercise that fallback only when changing boot/OTA/recovery behavior.
Preserve coredump and NVS evidence before last-resort ROM provisioning.

## Development and release versions

Record every product behavior/source batch in this project's `CHANGELOG.md`
under `Unreleased` during development. When finalizing a release, update both
`product.json.product.version` and the top-level `PROJECT_VER` in the same
commit as the released behavior. A local review handoff uses targeted tests
and incremental builds. Use a patch for compatible fixes, a minor for compatible
features, and a major for a breaking product API, persistence, asset contract
or required consumer migration. Release versions are stable `X.Y.Z` only:
leading-zero components, prerelease suffixes and build metadata are rejected.
Move released entries out of `Unreleased` into a dated SemVer heading. Baseline changes are recorded separately in the
baseline repository's version and changelog; if one task changes both, update
both histories.

The normal CMake configure is release-strict: it fails when these three
versions diverge, when the latest release heading is not exactly
`## <SemVer> — YYYY-MM-DD`, when its date is invalid, or when `Unreleased` is
not empty. The dated release section must contain at least one entry. Run the
same strict check directly before more expensive release tests:

```sh
python3 third_party/mosaico-idea-sdk/tools/verify_product_version_metadata.py \
  --release-gate .
```

While a change is in progress, keep its notes under `Unreleased` and opt into
an explicitly non-release configure. Development mode relaxes only the empty
`Unreleased` requirement; it still verifies the manifest, CMake version and
latest dated release heading:

```sh
python3 third_party/mosaico-idea-sdk/tools/verify_product_version_metadata.py \
  --development .
idf.py -B build -D MOSAICO_DEVELOPMENT_BUILD=ON reconfigure
```

Before handoff, choose the next SemVer, move those notes into a valid dated
release heading, update `product.json` and `PROJECT_VER`, then rerun the strict
command with `--release-gate` from a clean committed HEAD and a fresh release
build directory. That gate compares `HEAD` with `HEAD^`: a commit that changes
or deletes delivery files must increment the product SemVer and update
`product.json`, `PROJECT_VER`, and `CHANGELOG.md` together; a metadata-only
commit cannot complete a release after an earlier unversioned change.

All coding agents use this project's `AGENTS.md`, which locates the shared
framework instructions. `CLAUDE.md` contains only `@AGENTS.md`; Cursor and
Codex read `AGENTS.md` directly. Maintain product-specific guidance there.

Create a product from the baseline repository:

```sh
python3 tools/new_mosaico_product.py \
  --id example-product \
  --name-en "Example Product" \
  --name-zh "示例产品" \
  --output ../example-product
```

The generator reports the baseline remote, exact HEAD and dirty state. A clean
baseline produces exact submodule commands. If it reports `BASELINE DIRTY: yes`,
it deliberately leaves the commit placeholder unresolved: review and commit the
baseline, then obtain its new clean commit and URL directly. Do not rerun the
generator into the existing product output. Publish that commit only when
authorized and required by remote product consumers. Run the reviewed commands
in the product repository; their shape is:

```sh
git submodule add "$BASELINE_GIT_URL" third_party/mosaico-idea-sdk
git -C third_party/mosaico-idea-sdk checkout --detach "$REVIEWED_BASELINE_COMMIT"
git add .gitmodules third_party/mosaico-idea-sdk
```

The generator has already rewritten the copied dependency lock's local BSP
paths (`espressif__spi_nand_flash`, `espressif__dhara`) and ESP-Iris path to this pinned gitlink layout. Commit the resulting `.gitmodules`,
gitlink and reviewed lock with the product. A fresh clone restores the exact
commit with:

```sh
git submodule update --init --recursive
```

These values have separate meanings:

- the committed `third_party/mosaico-idea-sdk` gitlink SHA pins the baseline source;
- `MOSAICO_IDEA_SDK_ROOT` only locates a checkout;
- `baseline.compatibility` and `baseline.revision` in `product.json` validate
  the selected checkout's product contract and do not pin source;
- `baseline.scaffold_revision` requires the matching baseline-owned CMake,
  sdkconfig, partition and dependency inputs;
- `adapter.abi_version` is a separate product descriptor ABI.

The Mosaico native-480 retained-recovery contract is compatibility
`>=0.9.0`, contract revision 1, scaffold revision 5 and adapter ABI 3.
Preserve all four values for compatible baseline updates; migrate the
complete baseline-owned scaffold and product version when moving from scaffold
3.

Verify the pin, clean submodule and manifest contract before a release build:

```sh
python3 third_party/mosaico-idea-sdk/tools/verify_product_baseline.py .
```

Build release firmware only through the baseline-owned isolation gate:

```sh
source "$HOME/.cache/mosaico/esp-idf-188e3e55bb20/export.sh"
MOSAICO_KEEP_PRODUCT_RELEASE_BUILD=1 \
  third_party/mosaico-idea-sdk/tools/test_product_firmware_release.sh .
```

It clones the exact committed product `HEAD`, initializes the exact baseline
gitlink from the already verified local submodule repository, and rejects
hidden Git index flags, symbolic links, unsupported nested gitlinks and tracked
generated inputs in both committed trees. It downloads a new locked
`managed_components` tree, uses a fresh build-local `sdkconfig`, verifies the
resulting configuration, dependency lock and bundled BSP inventory, and
detects product/baseline `HEAD` drift. Shallow histories are rejected because
they cannot prove the delivery commit against `HEAD^`; replacement refs and
legacy grafts are rejected before release objects are read. The gate also
requires the pinned baseline commit to pass its own release-metadata gate; an
exact but unversioned development commit is not a release baseline. Ignored
files in either original working tree cannot enter the artifact. A direct
`idf.py build` remains useful development feedback, but is not release evidence.

Validate content and resource declarations before building:

```sh
python3 third_party/mosaico-idea-sdk/tools/validate_product_manifest.py product.json
```

Normalize a design delivery into the checked-in product content before
validation. The importer rejects missing translations, fractional pixels,
zero-sized regions, duplicate IDs and geometry outside the 480 x 480 screen;
it never silently clamps a design:

```sh
python3 /path/to/mosaico-idea-sdk/tools/import_product_content.py \
  --copy /path/to/delivery/copy.json \
  --layout /path/to/delivery/layouts.json \
  --output-copy content/copy.json \
  --output-layout content/layout.json
```

## Product fonts and delivery animations

Mode/style labels and the product display name are rendered by baseline
chrome fonts; `validate_product_manifest.py` warns (or fails with
`--strict-fonts`) when a label needs characters outside the baseline charset,
because a product-owned font cannot fix baseline-rendered chrome. Everything
else chooses font ownership deliberately: reuse a baseline tier when its
charset, metrics and layout fit, or generate and track product tiers when they
do not. Dynamic provider/user/AI text needs intentionally broad coverage.

An explicit tier `subset` keeps its declared whitespace and Unicode
code-point order. The generator adds any missing decimal digits once, so a
dynamic numeric tier can list only its extra date, unit or status characters
without duplicating `0` through `9`.

```sh
node /path/to/mosaico-idea-sdk/tools/generate_product_font_manifest.mjs \
  --product product.json --copy content/copy.json \
  --extra quotes.txt --tiers fonts/tiers.json \
  --font /path/to/Font.otf --out fonts/font_manifest.json
node /path/to/mosaico-idea-sdk/components/mosaico_fonts/tools/generate_fonts.mjs \
  --manifest fonts/font_manifest.json --font /path/to/Font.otf
```

Mixed typography replaces `--font` with repeatable
`--font-source role=/path/to/Font.otf` arguments in both commands. Declare a
matching `fontRole` on every tier and always provide a `cjk` role: ASCII
glyphs use the tier's semantic role while non-ASCII glyphs use `cjk`. Source
paths must have distinct basenames unless multiple roles reuse the exact same
file, because the generator stages them together. The legacy single-font
output remains unchanged when only `--font` is used.

`generate_fonts.mjs` writes the product's fonts as glyph store files
(`fonts/glyphs/*.mgf`), which the font gate checks; product scenes use them
with product ABI v3. Delivery GIFs or rendered Lottie/PNG sequences become
Flash-mapped frame strips the same reviewed way:

```sh
python3 /path/to/mosaico-idea-sdk/tools/convert_product_animation.py \
  --input /path/to/delivery/mascot.gif --size 160x160 --max-frames 12 \
  --output assets/mascot.strip --emit-header include/anim_strip.h
```

The tool prints the `content.assets` entry to declare; a strip drawn straight
from Flash needs no `working_bytes`.

Build a generated standalone product directly only for fast development
feedback. Work in progress with pending `Unreleased` notes requires the
explicit development option:

```sh
idf.py -B build -D MOSAICO_DEVELOPMENT_BUILD=ON build
```

For joint baseline/product development only, verify and select an external
checkout explicitly. This mode does not prove a release pin:

```sh
EXTERNAL_FRAMEWORK="/absolute/path/to/mosaico-idea-sdk-development"
FW_DEV_BUILD="$(mktemp -d "${TMPDIR:-/tmp}/mosaico-fw-dev.XXXXXX")"
python3 "$EXTERNAL_FRAMEWORK/tools/verify_product_baseline.py" . \
  --baseline-root "$EXTERNAL_FRAMEWORK" \
  --development-external
idf.py -B "$FW_DEV_BUILD" \
  -D MOSAICO_DEVELOPMENT_BUILD=ON \
  -D MOSAICO_DEVELOPMENT_EXTERNAL_SDK=ON \
  -D "MOSAICO_IDEA_SDK_ROOT=$EXTERNAL_FRAMEWORK" reconfigure
idf.py -B "$FW_DEV_BUILD" build
python3 "$EXTERNAL_FRAMEWORK/tools/verify_sdkconfig.py" \
  "$FW_DEV_BUILD/config/sdkconfig.h"
```

Run the composed product in the real ESP-GSP simulator from the framework:

```sh
python3 tools/gsp_runtime_preview.py --product /absolute/path/to/product \
  --build-dir /absolute/path/to/product/build-gsp
python3 tools/gsp_runtime_run.py --product /absolute/path/to/product \
  --script /absolute/path/to/product/tests/runtime.script \
  --build-dir /absolute/path/to/product/build-gsp --out /absolute/path/to/evidence
```

The evidence directory stores the build's original manifest as
`product-<sha256>.json`. The `checks.txt` for each run names that snapshot.
Use a separate evidence directory for each run to keep its captures and logs.

`build.common_sources` and `build.simulator_sources` compile into this runtime;
firmware uses `common_sources` and `firmware_sources`. `ui.gsp.fragments`
contains exactly one fragment for each mode (1–6). Product names, bindings and
native call actions stay in `ui.gsp.namespace`; generated event helpers and
`on_scene_event` require the `scene` capability. Native product actions are
suspended while system overlays own input. Use generated helpers from runtime
callbacks only; `mosaico_gsp_product_ui()` returns that render thread's UI handle.
The linker enforces per-product font/tile byte budgets and reserved input zones.

The template's `product_board_config_get()` is selected by the manifest for
both targets. Add optional clock/state/portal/MCP descriptors there instead of
duplicating board setup in `main.c` or host-only product code. Host tests
can use `sim/mosaico_board_product_sim.h` to inject deterministic snapshots,
persisted state and PCM contention.

Multi-module products declare build inputs without editing CMake:

```json
"build": {
  "common_sources": ["main/product_board_config.c", "src/model.c"],
  "firmware_sources": ["src/device_provider.c"],
  "simulator_sources": ["host/mock_provider.cpp"],
  "include_dirs": ["include"],
  "private_requires": ["esp_timer"]
}
```

`adapter.source` is already compiled for both targets and must not appear in
any source list. `common_sources` is compiled for both targets and is the place
for portable product state/configuration. `firmware_sources` is ESP-IDF-only;
`simulator_sources` must remain host-compatible and is simulator-only.
`include_dirs` applies to both. `private_requires` is passed only to the
ESP-IDF main component. Every source is declared in exactly one list, and every
path must exist inside the product directory.

A maintainable product normally uses this ownership split:

```text
main/product_content_adapter.c   product definition and hit targets (mosaico_touch.h)
main/product_board_config.c      immutable board service declaration
src/model.c                      portable latest-value model / state machine
src/device_provider.c            ESP-IDF tasks, sockets and physical sensors
host/mock_provider.c             deterministic simulator fixtures
```

Start product-owned tasks from `on_start()` and synchronously stop their event
producers in `on_stop()`. Providers publish a locked or immutable snapshot and
post a bounded event/invalidation; they never call the UI. Portal and MCP worker
callbacks post bounded commands to the same product owner instead of mutating
the model directly.

Use a board realtime network lease for a user-visible live stream or urgent
alert delivery. The lease API is fixed-capacity, thread-safe and independent of
XiaoZhi's private Wi-Fi request, so one subsystem cannot disable the other's
performance policy. Release every valid handle exactly once; normal background
refreshes should retain the default modem power save.

Keep `product.json`, `content/copy.json` and `content/layout.json` under review.
The configure step generates `mosaico_product_manifest.h/.c` inside the selected
build directory. The template adapter consumes those generated copy, mode,
style and layout tables directly. Device firmware and a manifest-selected simulator both
validate the generated contract before board startup, so descriptor/manifest
drift fails with an explicit reason instead of rendering stale content.
Every regular file below `assets/` must be listed exactly once in the manifest;
an unlisted file fails configuration. Keep the baseline compatibility,
contract revision and scaffold revision unchanged until the selected baseline
validator explicitly requires an upgrade; migrate the complete scaffold before
changing its revision, and never derive these values from a tag or commit. Update
positive resource estimates whenever content or features change. Estimates
cover the complete baseline-linked firmware plus expected runtime allocations,
not only the adapter source. Check
Flash and static internal RAM from the Map file, then confirm dynamic internal
RAM and PSRAM peaks on hardware. Generated `sdkconfig`, `managed_components`,
build directories and editor caches must not be committed.
Scaffold 5 budgets 256 KiB of static internal RAM; the empty product template
uses about 236 KiB with ESP-Iris enabled, leaving a deliberately bounded margin
for product-owned static data. Keep the estimate current and validate dynamic
headroom on hardware rather than treating that margin as heap evidence.

During CMake configuration the validator emits ordered parallel lists in
`MOSAICO_PRODUCT_ASSET_FILES`, `MOSAICO_PRODUCT_ASSET_IDS`,
`MOSAICO_PRODUCT_ASSET_TYPES`, `MOSAICO_PRODUCT_ASSET_STORAGE` and
`MOSAICO_PRODUCT_ASSET_SOURCE_SIZES`/`MOSAICO_PRODUCT_ASSET_WORKING_SIZES`,
together with asset count, actual total bytes, Flash estimate and Flash budget.
The matching `MOSAICO_PRODUCT_ASSET_*` names remain read-only compatibility
aliases for existing integrations. Packaging consumes the
validated order instead of scanning the directory independently, so a logical
asset ID always maps to the same mmap index until the manifest order changes.
Generated uniform-suffix package slots prevent the mmap packer's
extension-first sort from regrouping mixed source formats.

The validator also always generates `mosaico_product_asset_contract.h/.c`, even
when the manifest has no assets. This is the target-neutral contract for
logical enums, type/storage metadata and source/working sizes. A source listed
in `build.common_sources` may include that header and use, for example,
`MOSAICO_PRODUCT_ASSET_AMBIENT_LOOP` plus
`mosaico_product_asset_metadata_get()` without ESP-IDF conditionals; the exact
same source is compiled by firmware and the manifest-selected simulator. Enum
names are derived from manifest IDs, so product code must not duplicate an
asset enum or use a numeric mmap slot as a logical ID.

Every asset source is packaged into the dedicated `product_assets` Flash
partition. `storage` is the intended working location after product code loads
or decodes the source: `flash` means direct mmap/read-only use, while `psram`
and `internal_ram` require an explicit positive `working_bytes` value. Use the
maximum simultaneous decoded/copied workspace, not the compressed source file
size. The validator sums those reservations against the corresponding RAM
estimate and budget. It conservatively assumes all RAM-designated workspaces
can be resident together. A direct-mapped Flash asset omits `working_bytes` (or
sets it to zero).

When assets are present the firmware build additionally generates
`mosaico_product_assets.h`. It includes the neutral contract for source
compatibility and adds only the firmware mmap configuration,
`MOSAICO_PRODUCT_ASSETS_CONFIG_DEFAULT()` (or the C++-friendly
`mosaico_product_assets_config_default()`) for `mmap_assets_new()`. The packaged
image, including its mmap table and alignment overhead, is measured by the
build budget gate. Install it through the reviewed recovery-preserving device
workflow; the normal application's `idf.py flash` is not a routine deployment
path.

The simulator links the generated `mosaico_product_asset_simulator.h/.c`
provider. Simulator-only sources can call
`mosaico_product_asset_simulator_source_path(logical_id)` to open the original
validated manifest file. These absolute host paths never enter the firmware
binary. Keep file I/O in `build.simulator_sources`; common adapter code should
depend only on the neutral contract, while firmware-only mmap ownership stays
in `build.firmware_sources`.

The budget gate adds internal-RAM asset working reservations to static
internal-RAM Map usage. Builds also verify the final memory configuration and
emit `build/memory-report.json` with code/data/BSS and archive placement. Follow
the selected framework's `docs/SRAM-OPTIMIZATION.md`; justify each new internal
allocation and test at least 32 KiB internal minimum and 24 KiB largest block
under the product workload. It reports PSRAM reservations separately because only a
hardware high-water test can measure the rest of the dynamic PSRAM workload.

## Reusable SDK components and host targets

Products that build custom 480×480 canvas views, audio/DSP utilities, JPEG/zlib
pipelines, QR rendering, or offline timezone/lunar tools can link the SDK's
standalone C11 components via `build.private_requires` (or `main/CMakeLists.txt`)
on ESP32-S31 and via `cmake/mosaico_host_components.cmake` (`mosaico::sdk_host`)
in host tests. See `third_party/mosaico-idea-sdk/docs/REUSABLE-COMPONENTS.md`
and `third_party/mosaico-idea-sdk/examples/canvas_app_demo/README.md`.
