# Product migration evidence

Use this tracked file for the migration plan, applicability decisions and
pre-release review summary. Freeze it with the product release source; final
build and hardware results live only in the external record keyed by that
clean product HEAD. The authoritative procedure is the baseline pinned by
this product at
`third_party/mosaico-idea-sdk/docs/PRODUCT-MIGRATION-480.md`. An external
`MOSAICO_IDEA_SDK_ROOT` is evidence only in explicitly labelled joint-development
builds.

Do not paste final firmware hashes back into this file after building: that
would change the release source and recursively invalidate the build. Store
logs, screenshots, manifests and hashes in an immutable CI/release artifact.
This file may reserve the stable artifact URI before source freeze, but the
artifact itself records the final product HEAD and its own digest afterward.

Use `PASS`, `FAIL`, `N/A` or `PENDING` for evidence available before source
freeze. `N/A` requires a rationale. `EXTERNAL` is reserved for a post-freeze
release/hardware result whose authoritative status lives at the immutable URI
above. A generated minimal product does not have to implement MCP, voice,
product fonts, providers or haptics; their rows become applicable only when
its manifest, board config or sdkconfig enables them.

## Evidence identity

| Field | Value |
|---|---|
| Product repository / planned release branch / pre-migration base HEAD | |
| Product dirty status | |
| Pinned baseline gitlink / remote reachability | |
| Source or delivery revision/hash | |
| Device / chip / port / test date | |
| Build command and expected result | |
| Reserved immutable evidence URI | |
| Known pre-existing failures | |

## Source-to-target map

| Source state/screen | Target route/local state | Enter/exit/input | Data owner | Verification |
|---|---|---|---|---|
| | | | | |

## M0 - inputs and scope

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| Product, delivery and baseline revisions frozen | Yes | | `git status --short`; `git rev-parse HEAD` | Exact revisions recorded | PENDING | |
| Hardware/partition/persistence inventory complete | Yes | | Source and board review | No unknown owner/schema | PENDING | |
| Existing factory recovery, normal app and crash evidence inventoried before migration | Yes | | ESP-Iris status + on-device partition table + coredump query | Device ID, Boot ID, running partition and recoverable evidence recorded | PENDING | |
| Screen/state/transition/input inventory complete | Yes | | Source + design + baseline flow | Every state has entry/exit | PENDING | |
| Font/model/asset licenses and provenance reviewed | If used | | Manifest/source review | Every delivered binary traceable | PENDING | |
| Pre-migration test baseline recorded | Yes | | Product-specific | Old vs new failures separable | PENDING | |

## M1 - native 480 shell

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| Layout and selected simulator evidence use the native-480 profile | Yes | | `python3 third_party/mosaico-idea-sdk/tools/validate_product_manifest.py product.json --require-480-profile --require-versioned-sim-evidence --strict-fonts` | PASS | PENDING | |
| CMake enables `MOSAICO_PRODUCT_MIGRATION_480_GATES` | Yes | | Configure log / CMake review | Every later firmware build repeats profile/font gates | PENDING | |
| Importer or reviewed manual target map preserves intent | Yes | | Import report / mapping table above | No silent clamp/scale | PENDING | |
| Square corners and baseline chrome remain usable | Yes | | Simulator + hardware touch | No round-mask assumption | PENDING | |
| Navigation, return and modal actions are consistent | Yes | | Flow matrix | Explicit discoverable actions | PENDING | |
| High-impact writes preview and confirm | If present | | Product tests | Cancel/timeout/commit covered | PENDING | |
| Native flows use `t480`; legacy `t` is explained | Yes | | Flow review | One coordinate space per flow | PENDING | |

## M2 - ownership and lifecycle

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| Sources assigned to common/firmware/simulator owners | Yes | | Manifest/source review | Every delivery source compiled | PENDING | |
| Only the UI owner task mutates visible UI | Yes | | Concurrency review | Workers post copied events/snapshots | PENDING | |
| Async strategy matches provider/request/stream class | If async | | Interleaving tests | No late/stale mutation | PENDING | |
| Stop/cancel joins producers and invalidates callbacks | If async | | Lifecycle tests | No post-stop callback | PENDING | |
| Cross-queue ordering is explicitly tested | If multiple queues | | Host/state-model test | Both arrival orders safe | PENDING | |
| Public descriptor/context pointers live for process lifetime | If supplied | | Static/lifecycle test | No stack/temporary pointer | PENDING | |

## M3 - fonts, assets and persistence

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| Every baseline-rendered string is declared and covered | Yes | | Strict manifest + manual owner inventory | Declared chrome PASS; no undeclared chrome literal | PENDING | |
| Product font provenance/UI coverage passes | If product font exists | | Configure/release gate | Manifest and glyph coverage PASS | PENDING | |
| Dynamic text uses an intentionally broad font | If dynamic text exists | | Long/mixed text flow | No tofu or bare truncation | PENDING | |
| Assets declared once and working set budgeted | If assets exist | | Manifest/release gate | Flash and runtime budgets PASS | PENDING | |
| Product state migration and corruption matrix passes | If product state exists | | Native/host tests | Old/current/corrupt/unknown handled | PENDING | |
| System settings survive UI/MCP/restart independently | If settings exposed | | Hardware matrix | Brightness, volume, mute, UI sounds, haptics independent | PENDING | |

## M4 - providers, voice and MCP

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| Provider lifecycle is independent of voice readiness | If provider exists | | Offline/start-stop test | Data still recovers without voice | PENDING | |
| Latency-sensitive traffic owns a realtime lease | If live/urgent traffic exists | | Lease balance test | Acquire/release exactly once | PENDING | |
| Fresh MANUAL follow-up generations settle correctly | If continuous voice enabled | | 3-turn + silence/error/offline tests | LISTENING between turns; correct final state | PENDING | |
| Wake label/model/sdkconfig/srmodels agree | If wake enabled | | Build artifact inspection | One selected model matches UI copy | PENDING | |
| MCP registration is fail-closed and reconnect-safe | If MCP enabled | | Host + reconnect test | Complete tool set after reconnect | PENDING | |
| Cloud initialize/list and real tools/call recorded separately | If MCP enabled | | Sanitized hardware log | Discovery and execution both proven | PENDING | |
| Idempotent settings apply/read back immediately | If settings tools exist | | UI/MCP/hardware matrix | Same final logical state | PENDING | |
| Irreversible/user-collection writes require confirmation | If high-impact tools exist | | Interleaving/timeout tests | No same-turn commit or silent eviction | PENDING | |

## M5 - deterministic simulator

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| New fixture/flow names use `.vN.json` | Yes | | Manifest review | Reviewed versions not repurposed | PENDING | |
| Every step has bounded semantic/visual assertion | Yes | | Selected runner | Flow PASS within deadline | PENDING | |
| RGB565-faithful 480 x 480 captures reviewed | If screenshots used | | Pixel + visual gate | Full frame, no stale partial capture | PENDING | |
| Languages and all applicable failure states covered | Yes | | State matrix | No missing target state | PENDING | |
| Simulator limitations separated from hardware claims | Yes | | Evidence review | No audio/touch/motor overclaim | PENDING | |

## M6 - hardware and release

| Requirement | Applicable | Owner | Command/test | Expected | Result | Evidence |
|---|---|---|---|---|---|---|
| The esp-mosaico-utils Recovery is provisioned and retained | Yes | | `migrate_to_utils_recovery.py` evidence + `mosaico.py iris list --details` | Pinned Recovery version runs from `vibe_mode` (`app/test`); OTA writer available only there | PENDING | |
| Normal firmware is installed through the Recovery | Yes | | `mosaico.py iris app-update` record + post-boot status | Intended version runs from `ota_0`; ELF SHA-256 matches; normal `idf.py flash` not used | PENDING | |
| Partition/model/font/asset changes use a System Update | If changed | | `mosaico.py iris system-update` record + inventory result | Required data updated without overwriting the Recovery, NVS or identity; at most four components per update | PENDING | |
| Normal → recovery → normal drill preserves device identity | Yes | | ESP-Iris status before/after both transitions | Same Device ID; new Boot ID each boot; healthy return to `ota_0` | PENDING | |
| Coredump retrieval and last-resort evidence preservation are proven | Yes | | Gateway coredump + recovery record | Crash evidence retained before any ROM provisioning | PENDING | |
| Touch, panel brightness, keys and feedback pass | If hardware exposes them | | Hardware matrix | Valid taps only; no drag vibration | PENDING | |
| Voice/wake/barge/follow-up/reconnect pass | If voice enabled | | Quiet acoustic matrix | No stale generation/reply | PENDING | |
| Provider and MCP reconnect paths pass | If enabled | | Network fault test | Fresh operation after reconnect | PENDING | |
| Minimum stress run passes | Yes | | Record the product-defined duration, cycles and affected scenarios | No leak/drop/watchdog regression | PENDING | |
| Baseline commit is clean and remotely obtainable | Yes | | Baseline verifier / `ls-remote` | Product gitlink can clone | PENDING | |
| Clean isolated release gates pass | Yes | | Baseline then product gate | PASS from committed source | PENDING | |
| Immutable release record contains sizes/hashes/device results | Yes | Release owner | Evidence URI above | Record refers to exact clean HEAD | EXTERNAL | Reserved URI is frozen above; final status lives there |

## Scaffold 3 to 4: esp-mosaico-utils Recovery

Scaffold 4 replaces the framework-owned recovery writer and the
`mosaico-retained-recovery-1m-v1` layout with the esp-mosaico-utils Recovery
and the current `mosaico-retained-test-2m-v2` layout. Recovery 0.2 runs in
`vibe_mode` (`app/test`) and uses a boot intent in NVS to select Recovery.
Only `product_assets` keeps its offset and size. The Recovery owns the first
2 MiB (with a 128 KiB `coredump`, was 1 MiB); `nvs` grows to 64 KiB at
`0x200000`, `ota_0` moves to `0x210000`,
`model` shrinks to 384 KiB at `0x910000` and `font` grows to 3.63 MiB at
`0x970000`.

1. Pin the framework commit that introduces scaffold 4 and run
   `git submodule update --init --recursive`: the framework now carries
   `third_party/esp-mosaico-utils`.
2. Replace the baseline-owned files with the template's: `partitions.csv`,
   `sdkconfig.defaults` (drop `CONFIG_MOSAICO_IRIS_RECOVERY` and
   `CONFIG_MOSAICO_RECOVERY_IMAGE_*`), `CMakeLists.txt`
   (`MOSAICO_PRODUCT_SCAFFOLD_REVISION_IMPLEMENTED 4`, the System Update
   include), `idf_ext.py` and `product.json` `baseline.scaffold_revision: 4`.
3. Regenerate `dependencies.lock` with a reconfigure. `esp_iris` becomes a
   local path under the framework's utils submodule.
4. Migrate each board once, in ROM download mode, with the framework's
   `tools/migrate_to_utils_recovery.py`: it keeps NVS (Wi-Fi, settings) by
   copying it to the new offset. Then install with
   `python3 mosaico.py iris app-update`.
5. Bump the product major version: a scaffold-3 board cannot take a scaffold-4
   image over the air.

## Remaining hardware-only checks

-

## Explicit deviations

| Deviation | Owner | Rationale | Risk | Revisit trigger |
|---|---|---|---|---|
| | | | | |

## Scaffold 4 to 5: ABI v3 product scenes

Scaffold 5 keeps the retained Recovery partition layout and composes the
product's Home scenes into the system bundle. Migrate these inputs together:

- Select the framework's 8.x compatibility range, scaffold revision 5 and
  adapter ABI 3 in `product.json`.
- Add `ui.gsp.namespace`, one local fragment per mode, and measured font/tile
  budgets. A single-mode product needs one fragment; the placeholder's three
  modes are no longer required.
- Compile portable providers from `common_sources` in firmware and the real
  simulator. Keep device-only services in `firmware_sources` and deterministic
  host providers in `simulator_sources`.
- Use the generated product-only binding and native event helpers from product
  callbacks. Native event targets are separate transparent children, suspended
  while system UI owns input. Validate an overlapping system control and Back,
  as well as blocked product callbacks, on the real simulator.
- Keep framework board/recovery policy in its shared sdkconfig defaults; the
  product defaults file contains only genuine product overrides. Review the
  dependency lock against the selected framework, including the exact ESP-Iris
  revision used by the retained Recovery and Gateway protocol.
- Verify saved product state is restored before `on_start`; the shipping
  template provides a validated counter state and queues saves after a tap.

Record simulator evidence for product mode navigation, bound text changes,
Settings/Back, guide dismissal and overlay ownership. Hardware acceptance must
also cover an application update, startup, a touch action, queued state save
and restart recovery on the selected board.
