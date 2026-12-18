# Development workflow

## Choose the scope first

Local iteration uses targeted checks and persistent build directories. Keep
release metadata in the versioned project files and keep generated output out of
the source tree. A fast PASS is scoped smoke evidence only.

Start with `python3 tools/check_dev.py --files PATH... --list`, then execute
that selection without `--list`. Supply task-owned paths, not every dirty file.
Unknown paths require an explicit `--sim --tests REGEX --no-skip` choice. Broad checks require `--all`. Use the change map to locate the owner.

Pick the check that observes the changed behavior and a nearby failure mode.
A surface's quick gate is sufficient when it covers that behavior; use its
full gate for states omitted from the subset, shared rendering or baseline
changes. Run `--prove-bugs` when changing an oracle/comparator, not on every
commit. Choose a focused native input flow when interaction changes. Full
corpus audits and release gates are separate tasks. Run one incremental
firmware build after native source changes settle. The table lists available
checks, not a checklist to execute in full.

## Change map

| Change | Start reading/editing | Additional verification |
| --- | --- | --- |
| Product content scene | The product application's GSP scene and adapter | The product's scene-link check, GSP runtime and product-specific tests |
| System countdowns and reminders | `mosaico_runtime_scheduler.c`, `mosaico_reminders.c`, `mosaico_countdown.c`, `board_schedule_mcp.c`; [contract](SCHEDULING.md) | `system_scheduler`, `system_scheduler_mcp`, `reminder_model`, `wake_endpoint_owner`, `wake_followup_idle_owner`; hardware speech and automatic exit separately |
| Product frame cadence / periodic deadlines | `mosaico_core/src/mosaico_runtime_product.c`, `private/mosaico_time.h` | `check_dev.py --files ...` selects deadline/wrap and product-boundary checks; scheduler changes also need the affected product's native GSP flow or `tools/test_gsp_product_runtime.py` |
| Shared UI chrome | `mosaico_core/src/mosaico_runtime_chrome.c` manages shared status, HUD, mode and screen overlays. Optional pages use the same rendering owner. | `tools/gsp_chrome_gate.py`, `tools/gsp_surface_gate.py` |
| Product-first startup | `mosaico_core/src/mosaico_runtime_setup.c` dispatches only explicitly requested pages. Network UI lives in `mosaico_core/optional/mosaico_wifi_setup_ui/`. See [setup components](SETUP-COMPONENTS.md). | Run the GSP runtime and setup scripts with and without optional scenes. |
| Content transitions | GSP's Home page flow draws the pages and their motion; `mosaico_core/src/gsp/mosaico_ui_gsp_stage.c` watches it and reports the page it settles on; `src/mosaico_runtime_content_motion.c` owns the page and style commits (`runtime_nav_*`); `_gesture.c`'s `runtime_gesture_native_outcome()`, `runtime_nav_mode_released()` and `runtime_nav_panel_released()` apply GSP's outcome of a swipe or a pull | `check_dev.py --sim --tests '^runtime_gesture_interaction$'`; `tools/gsp_runtime_run.py` |
| Brightness / volume HUD | `mosaico_core/src/gsp/mosaico_ui_gsp_chrome.c` draws it; `_gesture.c` supplies continuous edge input and `_chrome.c` supplies applied values | `check_dev.py --sim --tests '^runtime_gesture_interaction$'`; `tools/gsp_chrome_gate.py` for the HUD's layout and limit/mute states |
| Status-bar icons | `mosaico_core/src/mosaico_runtime_chrome.c` owns state/visibility; `src/gsp/mosaico_ui_gsp_status.c` draws the bar with the icon font's masks (`mosaico_core/assets/icons/masks/`) and the battery fill | `tools/gsp_surface_gate.py` for the status bar's states; `node tools/generate_native_icons.mjs --verify` with the pinned Sharp environment for generated masks |
| Settings / Control Center | `mosaico_core/src/mosaico_runtime_panel.c` owns the page, routing, the settings shown, the notifications, the slider detent, the reset hold and the sheet's settle deadline; `src/gsp/mosaico_ui_gsp_panel.c` drives `ui/fragments/panel.json` (the drawer, its pages, rows and adjustment controls) and reports every control through `runtime_ui_event()` (see [The GSP UI](#the-gsp-ui)) | `tools/gsp_panel_gate.py` (fast test `ui_gsp_panel_quick`) and `tools/gsp_runtime_run.py` |
| Gestures / keys / brightness | `mosaico_core/private/mosaico_interaction.h` holds the thresholds as pure policy shared with the host tests; `src/mosaico_runtime_gesture.c`, `_keys.c` | `tools/gsp_runtime_run.py`; select host state-machine tests (`runtime_gesture_interaction`, `runtime_key_interaction`, `interaction_policy`) when their behavior changes |
| Product-facing touch/key helpers | `mosaico_core/include/mosaico_touch.h` (pure hit tests, reserved areas, gesture predicates, key decoder); the gesture `outcome` is set in `src/mosaico_runtime_gesture.c` | `check_dev.py --sim --tests '^(touch_helpers\|runtime_gesture_interaction)$'`; `examples/product_template` consumes the header, so the product tooling fast suite builds it |
| Fonts | the glyph store (`mosaico_fonts/glyphs/*.mgf`, `tools/glyph_store.py`; `tools/font_import.py` imports the rasteriser's output on regeneration) and `mosaico_fonts/tools/gsp_fonts.py` (proxies in `mosaico_fonts/gsp/`, GFB substitution, kerned and overlapping pairs; what it knows of gspc's containers is in `tools/gspc_format.py`); the gate `tools/gsp_font_grid.py` | `gsp_fonts.py proxies --verify` after a font change (`FONT-SOURCE.md`); `check_dev.py --sim --tests '^(gsp_font_tools\|font_grid_quick)$'`; the full `tools/gsp_font_grid.py` (under a minute) (use `--prove-bugs` when changing the checker) |
| Conversation font | its glyph store file `mosaico_fonts/glyphs/font_noto_common_24_4.mgf`, `mosaico_fonts/tools/gsp_fonts.py` (`merge_fallback`), `mosaico_fonts/gsp/mosaico_conversation_24.ttf`, `tools/mosaico_font_catalog.py`, `mosaico_fonts/src/mosaico_gsp_conversation_font.c`, the `font` partition; the gate `tools/gsp_conversation_font.py` | `check_dev.py --sim --tests '^conversation_font_quick$'`; the full `tools/gsp_conversation_font.py` (about 35 s, it also proves O14's bound over the whole font) (use `--prove-bugs` when changing the checker); the firmware build, which builds and sizes the catalog |
| The GSP UI (system scene, seam implementation, board glue) | `components/mosaico_core/ui/` (scene fragments, profile), `tools/mosaico_scene_link.py`, `cmake/mosaico_gsp_bundle.cmake`, `mosaico_core/src/gsp/` (the runtime's GSP entry `mosaico_gsp_runtime_entry.c`, the device start-up `mosaico_gsp_device_start.c`, the scene check both start-ups share `mosaico_gsp_scene_check.c`, the seam's root `mosaico_ui_gsp_root.c` and its GSP surfaces `mosaico_ui_gsp_*.c`, which share their GSP helpers in `mosaico_ui_gsp_surface.h`, the status bar in `mosaico_ui_gsp_status.c`, the voice card and activation page in `mosaico_ui_gsp_voice.c`, the boot overlay and the guide in `mosaico_ui_gsp_boot.c` and `_guide.c`, the control centre in `mosaico_ui_gsp_panel.c`), the board's `board_start_gsp.c`, `board_pump_gsp.c`, `board_display_gsp.c` and `board_metrics_gsp.c`, `sim/gsp/`; see [The GSP UI](#the-gsp-ui) | `check_dev.py --sim --tests '^(gsp_(scene_link\|system_scene\|activation_qr)\|qr_qoi\|ui_gsp_(chrome\|surface\|voice\|panel)_quick)$'`; select the affected surface, expanding to its full gate only for omitted states or shared rendering changes; select the native input flow for changed navigation; one incremental firmware build after native edits settle |
| Icons | `mosaico_fonts/tools/icon_font.py` (the glyph store's masks, `mosaico_core/assets/icons/masks/*.pgm`, as the icon font `mosaico_icons`, proxy and manifest in `mosaico_fonts/gsp/icons/`, placement rule in `FONT-SOURCE.md`); the gate `tools/gsp_icon_grid.py`; fades in `sim/test_icon_fade.c` | `icon_font.py proxy --verify` after a mask change; `check_dev.py --sim --tests '^(gsp_icon_tools\|icon_grid_quick\|icon_fade_parity)$'`; the full `tools/gsp_icon_grid.py` (a few seconds) (use `--prove-bugs` when changing the checker) |
| UI seam | `mosaico_core/private/mosaico_ui.h` (surfaces, events, clock, text filter, build; plain C), implemented in `mosaico_core/src/gsp/`; state stays in the `mosaico_runtime_*.c` owners, which name no GSP | The affected native gate/input flow (`parity/README.md`) when behavior changes; `check_dev.py --sim --tests '^runtime_core_behavior$'` |
| Voice and activation | `mosaico_core/src/gsp/mosaico_ui_gsp_voice.c` renders the card. `mosaico_core/optional/mosaico_xiaozhi_setup_ui/mosaico_ui_gsp_activation.c` renders activation codes on request. | `tools/gsp_voice_gate.py` and the setup script |
| Font source and generated glyphs | `components/mosaico_fonts/source/`, `FONT-SOURCE.md` and their generators | Manifest/proxy verification; do not hand-edit the glyph store |
| Voice | The owning `mosaico_voice/src/mosaico_voice_<owner>.c` — `transport`, `uplink`, `downlink`, `turn`, `tts`, `response`, `events`, `pcm`, `provision`, `realtime`; the owner task that coordinates them: `mosaico_voice/src/mosaico_voice.c` (the task, lifecycle, public API and shared status and admission helpers), `mosaico_voice/src/mosaico_voice_session.c` (audio session and uplink turn), `mosaico_voice/src/mosaico_voice_realtime_session.c` (realtime lease), `mosaico_voice/src/mosaico_voice_tts_flow.c` (TTS accept and drain), `mosaico_voice/src/mosaico_voice_protocol.c` (SDK callbacks and protocol mailboxes), with their context in `mosaico_voice/private/mosaico_voice_owner.h` and the stubs without XiaoZhi in `mosaico_voice/src/mosaico_voice_disabled.c`; UI side in `mosaico_core/src/mosaico_runtime_voice.c`; board side in `mosaico_board/src/board_voice.c` (lifecycle and turn mutex), `mosaico_board/src/board_voice_turn.c` (turn arbiter, wake and manual policy, follow-up tokens), `mosaico_board/src/board_voice_status.c` (voice status to runtime) and `mosaico_board/src/board_voice_playback.c` (reply, product and UI-cue PCM over the voice focus) | `check_dev.py --sim --tests '^voice_'` (compiled voice owners + `tools/test_voice_lifecycle.py`); `--tests '^board_voice_'` for the board owner (`sim/test_board_voice_manual_turn.c`); `tools/gsp_voice_gate.py` for UI; hardware checks for audio concurrency |
| Wake | `mosaico_wake/src/mosaico_wake.c` (AFE lifecycle, capture feed, fetch task, turn admission, local endpoint, public API); `mosaico_wake/src/mosaico_wake_followup.c` (the passive follow-up wait and its tuning shadows); `mosaico_wake/src/mosaico_wake_barge.c` (experimental speech barge-in, built only with `CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE`); `mosaico_wake/src/mosaico_wake_disabled.c` (the stubs without the wake word); the context they share in `mosaico_wake/private/mosaico_wake_internal.h`, the gate headers beside it | `check_dev.py --sim --tests '^wake_'` |
| Shared mobile provisioning portal | `components/mosaico_board/assets/provisioning/portal.html` (standalone HTML, CSS and localized copy) | `tools/test_provisioning_portal_asset.py`; with Playwright available, `tools/test_provisioning_portal_browser.py --output .cache/setup-ui-review/browser`; incremental firmware embeds the gzip asset |
| Network / provisioning transport | `mosaico_board/src/board_network.c` (the Wi-Fi owner) with `board_network_state.c` (the published state), `board_network_power.c`, `board_station_change.c`, `board_prov_*.c` and `board_session_ap.c` | `check_dev.py --sim --tests '^(network_owner|station_change)$'` (the real owner against host fakes), incremental firmware, hardware checks for radio/concurrency |
| Board start-up / events / display / metrics / status UI | `mosaico_board/src/board_start.c` (the start-up, the build-profile guards) with the UI's steps in `board_start_gsp.c` (`private/board_start.h`); `board_events.c` (the event queues and the drain the pump runs) with `board_pump_gsp.c`; `board_display_gsp.c`, `board_metrics_gsp.c`; `mosaico_hw_hooks.c` (every `mosaico_hw_*` hook) | `check_dev.py --sim --tests '^(gsp_runtime_entry_lifecycle\|board_product_store_reboot)$'`; the firmware build, with `sdkconfig.perf.defaults` after a change to the gesture suite |
| S31 core supply and restart | `mosaico_board/src/board_supply.c` (the 1.1 V regulator an older Recovery bootloader leaves low, the PVT hand-back and the digital-system restart; ESP-IDF runs the PVT auto dbias) | Firmware build; on hardware a restart loop and Recovery hand-overs through ESP-Iris, with a clean reset reason each time |
| ESP-Claw (built with `MOSAICO_WITH_ESP_CLAW`) | `components/esp_claw` (provider, pairing, portal routes), `components/esp_claw_runtime` (runtime start, NAND data, management-server authorization, secret masking), `sdkconfig.claw.defaults`, the opt-in block of `cmake/mosaico_baseline.cmake`, `vendor/esp_claw_runtime` with its `mosaico.patch` (`vendor/README.md`); the control centre's Claw row and page in `components/mosaico_core/ui/fragments/panel.json` and `components/mosaico_core/src/gsp/mosaico_ui_gsp_panel.c`; `docs/ESP-CLAW-INTEGRATION.md` | `check_dev.py --sim --tests '^(esp_claw_pairing\|ui_gsp_panel_quick)$'`; the full `tools/gsp_panel_gate.py` after a Claw row, page or AI-row change; firmware builds with and without the option, each in a build directory of its own |
| Expansion boards (subboards) | `mosaico_board/include/mosaico_board_subboard.h` (product ABI) and `src/board_subboard.c`; the host twin is `sim/mosaico_board_subboard_sim.c`; pins and revisions stay in the bundled BSP | `check_dev.py --sim --tests '^board_(subboard\|product_sim)_services$'`; keep the device and simulator contracts identical; hardware checks for real slot EEPROMs |
| Bundled BSP (board support package) | Never edited: `tools/sync_mosaico_bsp.py` creates `third_party/esp-mosaico` from the pinned esp-mosaico-bsp commit and the reviewed patches in `tools/patches/` ("Toolchain" below); the board code that calls it is `mosaico_board/private/bsp/` and the `board_*.c` units | `check_dev.py --sim --tests '^idf_ext_flash_guard$'`; both dependency locks; the GSP firmware build; on hardware display, touch, audio and the AEC reference line |
| Retained Recovery / flash guard | The Recovery itself is esp-mosaico-utils' (`third_party/esp-mosaico-utils`, pinned submodule). Here: `partitions.csv` (first five rows fixed by the Recovery), `cmake/mosaico_recovery_image.cmake` (contract check), `cmake/mosaico_system_update.cmake` + `tools/prepare_system_update.py` (bundles), `tools/migrate_to_utils_recovery.py` (first provisioning / 1m-v1 boards), `components/mosaico_iris` (app-side adapter), the two identical `idf_ext.py` copies | `check_dev.py --sim --tests '^(idf_ext_flash_guard\|recovery_)'`; after a Recovery or ESP-Iris pin change, `python3 mosaico.py iris app-update` on a device and the migration plan `--check-build` against a fresh build |
| Product tooling / manifest | The specific `tools/` entry point and test class | Fast tooling; the affected integration/release class when changing generators or gates |
| Build / dependency / configuration | Root `CMakeLists.txt`, `cmake/`, `sdkconfig.mosaico.defaults`, the owning `idf_component.yml` | Reconfigure affected profile, incremental build; clean build for a changed toolchain or release |
| Docs / agent workflow | The relevant instruction or guide | Linked paths, command help, and workflow tests; no firmware build |

Each `mosaico_runtime_*.c` owns its own behavior, but the shared scene state
still lives in one `mosaico_runtime_state_t R` declared in
`components/mosaico_core/private/mosaico_runtime_internal.h`. Changing a field
there reaches every runtime translation unit and the simulator, so prefer the
owning module's private header when adding state.

Search within the owning module first. The glyph store, `build*`,
`managed_components`, `.codex-runs`, and old delivery copies are not default
reading inputs. Use `docs/FIELD-NOTES.md` by topic for an existing product;
read it in full when creating or migrating a product. Architecture, migration,
recovery and release guides are conditional references, not a per-edit checklist.

The compiled C-extraction tests (`tools/test_iris_ota_*.py`,
`tools/test_realtime_followup_state.py`, `tools/test_voice_keyword_arm.py`)
read C functions by name through `tools/source_text.py` (`definition()`,
`body()`).

Use persistent `build-<purpose>` directories, for example `build-application`,
`build-abi3-acceptance` or `build-framework`. Keep different toolchains and build
profiles separate. `build-ci-*` is reserved for fresh CI runs; release gates
create isolated committed-source directories. Removing old build directories
is separate cleanup and is never required for a normal incremental build.

Restoring a managed dependency can give its sources timestamps older than the
existing objects. If a device failure contradicts the current source, inspect
the linked object before changing runtime settings: an old function signature
can survive reconfiguration. Once confirmed, remove only that component's
generated `.obj` and `.a` files in the build directory and rebuild incrementally.
This resolved the reference firmware's `invalid target config` startup failure
in `esp_display_present`; the display settings were already correct.

## CI acceptance

Feature-branch pushes run only `workflow-checks`: the scoped workflow contracts,
with no IDF, GSP tools, SDK cache, firmware build or screenshot replay. Its green
status does not certify product behavior. Merge requests, the default branch,
tags and scheduled pipelines run full acceptance; `MOSAICO_FULL_CI=1` explicitly
requests it on another branch. Push pipelines are suppressed when the branch
already has a merge-request pipeline, avoiding duplicate runs.

Full acceptance in `.gitlab-ci.yml` runs the host fast tier with `--no-skip`, the product runtime
integration, fresh reference/template firmware builds and a separate current-framework UI gate on a
Linux amd64 Docker-executor GitLab runner tagged `build`. Its minimal Ubuntu
container is pinned by digest. `tools/ci/bootstrap.sh` installs the host build
prerequisites, checks out the exact IDF commit via
`setup_pinned_idf.py --download`, installs the S31 toolchain and the signed GSP
tools in `gsp_tools.lock.json`, then checks their binary hashes. It also installs
the headless simulator's SDL/OpenGL libraries and the vendor-check patch tool.

Full acceptance jobs need network access to GitHub, PyPI, the Espressif component registry
and `dl.espressif.com`. They preserve logs and JUnit results as artifacts, reject
a change to either committed dependency lock, and use separate fresh build
directories for host, reference and template builds. Cached sources/tools are verified again before
use. A CI configuration or local container run is not proof that a GitLab
runner pipeline passed; record the actual pipeline URL when it has run.

`tools/framework_ui_acceptance.py` requires all 332 full-run native states,
surface events, voice hit/overflow answers, and panel input/view/transition
contracts across the four baseline files in `parity/`.

To reproduce a job in a disposable Linux amd64 checkout/container:

```sh
source tools/ci/bootstrap.sh
python tools/ci/run.py host
python tools/ci/run.py firmware
python tools/ci/run.py parity
```

`iris_source_pin` keeps the standalone manifest fallback, clean utils gitlink,
root/template lock sources and wire protocol aligned. Local lock paths must
resolve to the pinned utils checkout; CI also checks IDF's actual configured
component directory after configure/build. An inactive managed cache cannot
shadow the selected local source or cause a false failure.

On macOS, `mosaico.py iris` and `recover` opt their own process and inherited
Gateway Python into `tools/iris_host_compat`. It reads each matching ESP-Iris
CDC port's actual `IOUSBHostInterface`/`IOUSBInterface` number from IOKit;
pyserial 3.5 omits the former on Apple Silicon. Control interface 1 and data
interface 3 receive separate physical endpoint keys. Unknown Iris descriptors
are hidden with a diagnostic. The matching descriptors are VID `303a`, PID
`4002`, and an ESP-Iris product or the framework's exact `ESP-Mosaico` product;
other VID/PID/product combinations retain
their original metadata. No serial device is opened by enumeration. The child
bootstrap requires an exact project opt-in and adds only its own directory to
`PYTHONPATH`; it neither modifies the upstream submodule nor installs a global
`sitecustomize`.

The fast `vendor_source_consistency` check reverses each vendor's complete
`mosaico.patch` with zero fuzz in a temporary copy, then checks every retained
file against `tools/vendor_sources.lock.json`. Those hashes were independently
compared with the exact official upstream commit/registry archive; they are not
hashes of the modified vendor tree. The generated Claw WebUI is bound to its
upstream asset and generator inputs. The check is offline and changes no source.

## Toolchain

The verified environment is ESP-IDF master at exact commit
`188e3e55bb20505b5fa9dc49ee390bf42c58b4ee`. The build refuses another ESP-IDF,
because `board_supply.c` follows this one's ESP32-S31 supply and restart code;
`-D MOSAICO_ALLOW_IDF_MISMATCH=ON` only downgrades that to a warning for
experiments that are never installed through the Recovery. Create the checkout
from a local ESP-IDF repository, without network access:

```sh
python3 tools/setup_pinned_idf.py --commit 188e3e55bb20505b5fa9dc49ee390bf42c58b4ee
source ~/.cache/mosaico/esp-idf-188e3e55bb20/export.sh
```

A checkout without the `v6.2-dev` tag reports `v6.1-dev-8142-g188e3e55bb2`;
CMake identifies IDF 6.2.0 and the Mosaico target uses the ESP32-S31 RISC-V
toolchain (esp-16.1.0). `cmake/mosaico_recovery_image.cmake`,
`tools/verify_release_environment.py` and `Environment.template` name the
commit, and a recovery_migration test keeps them equal.

When either pin changes, check the hand-over both ways on a board. The remaining
stack is CMake, Python 3 with Pillow/Playwright, and Node.js 20+ for font generation
and browser design tooling. Do not release from a later floating master revision
without reviewing and updating the exact pin.

```sh
python3 -m pip install pillow playwright
```

The board support package is bundled under `third_party/esp-mosaico`; a
sibling checkout is not required. It holds five components of
[esp-mosaico-bsp](https://github.com/esp-mosaico/esp-mosaico-bsp) at
`92216013548b15d39ee760a7fe7cd3d86a55f2f3`: `components/esp-mosaico-bsp` (the
IDF component `esp-mosaico-bsp`, headers `bsp/esp_mosaico.h` and
`bsp/mosaico_boot_handoff.h`), `components/espressif__spi_nand_flash` (`1.4.4`),
`components/espressif__dhara` (`1.1.0`), optional
`components/mosaico_nand_storage` (`CONFIG_MOSAICO_NAND_STORAGE_ENABLE=y`), and
`components/joltwallet__littlefs` (`1.23.0`). Every
configure runs `python3 tools/sync_mosaico_bsp.py --verify`, which checks the
exact inventory against `SOURCE.json`. The framework sets
`CONFIG_BSP_DISPLAY_LVGL_ENABLE=n` (`verify_sdkconfig.py` forbids it): the BSP
hands the raw CO5300 panel and the touch handle to the renderer and pulls no
LVGL. Its drivers come from the registry and the locks: `esp_lcd_co5300`,
`esp_lcd_touch_cst9220` (the board's CST9217 touch controller),
`bmi270_sensor`, `bmm150`, `bq27220` (`^0.2`), and `esp_codec_dev`
(`~2.0.0-beta5`), the version the BSP's ES8311 set-up is written for;
`mosaico_board` pins the same.

Never edit the bundle. To move it, create it again from any clone that holds
the reviewed commit; the tool reads that commit's Git objects only, never the
clone's checkout:

```sh
python3 tools/sync_mosaico_bsp.py --source <esp-mosaico-bsp clone>
```

It applies the reviewed patches pinned by SHA-256 in the tool and in
`SOURCE.json`. The one patch today,
`tools/patches/esp-mosaico-bsp-lcd-touch-public.patch`, declares
`espressif/esp_lcd_touch` a public dependency of the BSP: `bsp/display.h`
includes `esp_lcd_touch.h`, and with the LVGL display off nothing else gives
the BSP's users that header. After a move, update the constants in
`sync_mosaico_bsp.py` and `cmake/mosaico_baseline.cmake`, re-solve both
dependency locks and keep `espressif/dhara` at 1.0.0 in them.

Joint BSP development requires an explicit
`MOSAICO_DEVELOPMENT_EXTERNAL_BSP=ON`, `MOSAICO_REQUIRE_BUNDLED_BSP=OFF`, and
`MOSAICO_BSP_ROOT` naming an esp-mosaico-bsp checkout whose two component
trees match the reviewed ones; that mode is not a release input. A pristine
checkout lacks the reviewed patch, so the GSP build stops at
`esp_lcd_touch.h`; apply the patch there (`git apply`) and set
`MOSAICO_ALLOW_UNVERIFIED_BSP=ON`, since the patched tree no longer matches.

## Fast feedback

```sh
python3 tools/check_dev.py --files tools/check_dev.py
python3 tools/check_dev.py --sim --tests '^(runtime_time_wrap|key_cancel_guard)$'
python3 tools/check_dev.py --last 3
```

The first command reuses `sim/build` and builds only the test targets for
the listed files. It reports missing or skipped checks. Use `--tests` for
a custom selection of fast tests.

`gsp_runtime_run.py` opens the full runtime evidence flow in the pinned GSP
simulator and records settled frames, motion sheets and the event log. The
final command reads the last three saved check summaries; it runs no checks.

Use `python3 tools/check_dev.py --sim --all --no-skip` for full host acceptance that
requires every selected CTest test to execute. CTest normally accepts skipped
GSP gates when pinned tools are missing; this option fails on a skip and
retains `ctest.xml` plus the policy result beside the run logs. Missing,
incomplete or malformed reports also fail. It can be combined with `--tests`
for a focused check.

The UI runs on GSP in the pinned simulator: `tools/gsp_runtime_run.py` drives
the real runtime through a script of touches and keys and writes its captures,
contact sheets and event log; the gates hold each surface to its pinned frames
(`parity/README.md`). Do not run another animation capture or heavy build
concurrently.

Run `python3 tools/check_dev.py --all` without `--sim` only for a broad host/tooling
review or before a delivery; it is not part of the small edit loop. `--last`
reads up to five compact result summaries without executing checks.
They describe the recorded source/run, not proof that later edits pass. Use
them for status and to find the existing log before deciding to rerun.



The first run in a new directory configures it. Use `--reconfigure` after manual
cache changes, `--config` for a multi-config build, `--jobs` to bound
concurrency, `--build-dir` for a separate simulator configuration and `--list`
to inspect steps without running them. The latest five completed successes and five failures stay in
`.codex-runs/development/`; a failure stops the sequence and prints a bounded
tail. Store durable evidence outside the automatic run directories. Each step has a 300-second timeout (`--timeout`); a timeout terminates
the child process group and records a failed run. `.codex-runs` may be a
symlink to an archive outside the repository (`ln -s <archive> .codex-runs`),
which keeps `find` and `grep -r` out of the run history. No matching tests is
an error, never a successful empty verification.

Select the checks needed by the edit; the smoke suite is not a prerequisite:

```sh
ctest --test-dir sim/build -R '^(wake_followup_gate|wake_barge_gate)$' --output-on-failure --no-tests=error
python3 tools/gsp_panel_gate.py --quick
python3 tools/test_product_tooling.py ProductGeneratorTests
```

CTest labels are `fast`, `integration`, and `release`; unclassified new tests
default to integration. The product-tooling runner partitions every class
exactly once: `python3 tools/run_product_tooling.py --suite release` (or
`integration`) runs another tier, `--match '*ClassName.test_name*'` selects
cases, `--timings PATH.json` saves every case duration and `--list` lists them.
Product test fixtures copy authored template inputs without build or
dependency caches. Full `ctest` and `sim/run/test_baseline.sh` keep complete
release coverage; do not use them as a default smoke check.

For host memory/undefined-behavior checks, build a separate instrumented tree
and run the native tests in it:

```sh
cmake -S sim -B /tmp/mosaico-sim-sanitize \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_C_FLAGS='-O1 -g -fsanitize=address,undefined -fno-sanitize=function -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined -fno-sanitize=function'
cmake --build /tmp/mosaico-sim-sanitize -j8
ctest --test-dir /tmp/mosaico-sim-sanitize -L fast --output-on-failure
```

## Firmware and template builds

```sh
source ~/.cache/mosaico/esp-idf-188e3e55bb20/export.sh
RUNNER=skills/idf-low-noise-build/scripts/idf_low_noise_build.py
python3 "$RUNNER" --project . build
```

Reuse this directory for ordinary device-code changes. Reconfigure after
changes to CMake, component manifests, dependencies or sdkconfig defaults;
select an external directory when testing a different toolchain. Every
configure checks the application against the esp-mosaico-utils Recovery
contract; the Recovery itself is never built here.

See the [build runner](../skills/idf-low-noise-build/SKILL.md) for logs and retention.
Keep generated `sdkconfig` in the build tree for its product.
For a finalized release, use the single firmware check described in
[Release policy](RELEASE-POLICY.md). It builds reference and template
applications from isolated committed sources with fresh managed components
and checks both against the pinned Recovery bundle.

For device status, application acceptance and rollback, use the
[Recovery guide](recovery-first-workflow.md).

### The GSP UI

ESP-GSP runs the precompiled system scene. The reference firmware uses
placeholder Home pages. Product builds compose ABI 3 product scenes. The
board's render task drains input and advances the runtime. ESP-IDF and
`sim/gsp` both build through `cmake/mosaico_gsp_bundle.cmake` with the pinned
GSP tools and glyph store.

```sh
python3 tools/gsp_sim_run.py --check --out /tmp/system.rgb565
```

This is the `gsp_system_scene` check. It compares the settled simulator frame
against the expected layout and reports skip status 77 if the pinned tools or
esp-gsp package are unavailable.

#### The board against the simulator

The firmware mirrors every presented region into a persistent PSRAM shadow
(`mosaico_iris_screen_gsp.c` wraps `esp_display_presenter_submit_buffer`), so
ESP-Iris screenshots work even though GSP repaints only changed regions. At
480x480 RGB565 this shadow is 460,800 bytes, plus a 28,800-byte coverage
bitmap. An active screen stream allocates one temporary 460,800-byte PSRAM
capture buffer and releases it when the stream ends; no framebuffer is added
to internal RAM. The default preview stream is one RGB565 frame per second,
and the device-to-browser mirror is read-only. The device check compares the
board's frame with the simulator's frame of the same bundle: build with a
static test scene in place of the system scene, install it with a System
Update, screenshot the board and compare.

```sh
python3 tools/gsp_device_test/make_scene.py      # --check: the committed scene is current
python3 "$RUNNER" --project . build --build-dir build \
  -D MOSAICO_GSP_DEVICE_TEST_SCENE=$PWD/tools/gsp_device_test/scene/devtest.scene.json
python3 mosaico.py iris system-update --device-id <id>
python3 <esp_iris.py> ctl --url <gateway> screenshot <id> device.png
python3 tools/gsp_device_test/compare_device_frame.py \
  build/esp-idf/mosaico_core/gsp_devtest/mosaico_devtest.materialized.gspb device.png diff.png
```

`devtest.scene.json` covers text, icons, translucent bands, rounded rects,
borders, circles and pills; `conversation.scene.json` sets conversation text
from the catalog in `font` (O13), which must be the system scene's catalog
(`cmp` the two `*_fonts.gspb` in `gsp_system/` and `gsp_devtest/`). All three
scenes render identically on the board and in the simulator. Configure again
with `-D MOSAICO_GSP_DEVICE_TEST_SCENE=OFF` to go back to the system scene, and
reinstall what the board ran before.

#### Frame rate on the board

Use the opt-in diagnostic profile and [hardware performance procedure](PERFORMANCE-BASELINE.md).
For remote pointer input, use the ESP-Iris Gateway's `input` command.
Coordinates are normalized to 0..10000. The board's drawer edge band is 48 px.
The simulator uses the pinned GSP bridge's 24 px default.

#### Runtime and surface checks

The [GSP architecture](GSP-UI-ARCHITECTURE.md) owns surface, input and rendering
constraints. The [parity gates](../parity/README.md) name the four current
native baselines and their commands. Use the affected gate for a surface,
`python3 tools/gsp_runtime_run.py --out DIR` for shared interaction flows, and
[the product template's runtime flow](../examples/product_template/README.md)
for product scenes.

### Internal RAM and PSRAM placement

Follow [SRAM optimization](SRAM-OPTIMIZATION.md) for memory changes, its rules
for new allocations and its acceptance gates. Builds emit `memory-report.json`;
static usage does not establish runtime headroom.

### Wi-Fi profiles and the provisioning scan

ESP32-S31 generates separate host-compatibility `CONFIG_ESP_WIFI_*` and
effective remote-radio `CONFIG_WIFI_RMT_*` profiles. The hardware-qualified
host profile uses twenty static TX buffers, thirty-two cached TX packets,
dynamic RX management buffers, eight management short buffers, TX AMPDU with a
six-frame BA window, and leaves RX AMPDU plus the Wi-Fi IRAM optimizations off.
The remote radio uses sixteen static TX buffers, the same thirty-two-packet TX
cache, static RX management buffers, thirty-two management short buffers,
TX/RX AMPDU with six-/sixteen-frame BA windows, and both Wi-Fi IRAM
optimizations. The generated-header verifier checks the two namespaces
independently; do not normalize this tested split. Repeat phone/PC association,
DHCP, captive-portal and station-transition tests on the target hardware
whenever either profile changes.

Provisioning must fill an empty Wi-Fi cache before switching the radio to
AP-only mode, including when stored credentials are still connecting. ESP-IDF
documents that `esp_wifi_scan_start()` returns `ESP_ERR_WIFI_STATE` during a
station connection and warns that automatic reconnect can starve scanning
indefinitely. The network owner therefore enters `PROV_PHASE_PRESCAN` first,
which suppresses its idle reconnect branches, drains the station connection,
retries from `WIFI_EVENT_STA_DISCONNECTED`, and falls forward to the stable AP
after scan completion, a non-state start error, cancellation, or the bounded
watchdog timeout. Never replace this with an APSTA live scan: channel hopping
can make the setup SSID disappear from the phone while it is trying to join.
See Espressif's
[scan-while-connecting guidance](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s31/api-guides/wifi-driver/station-scenarios.html#scan-when-wi-fi-is-connecting).

### Fail-closed NVS recovery

An NVS initialization error stops startup and preserves the existing partition.
The internal-stack factory-reset worker handles explicit application resets.
Use the [Recovery migration procedure](recovery-first-workflow.md#first-provisioning-or-migration)
for corrupt or incompatible partitions and preserve the NVS backup.

## Release validation

[Release policy](RELEASE-POLICY.md) owns versioning and the release command.
Local metadata feedback uses `python3 tools/verify_release_metadata.py --development`.
Choose simulator and hardware checks from the change map above. A normal
release does not require the full visual/stress suite or a destructive
rollback drill. Run those when rendering, load, boot, OTA or recovery behavior
changes. Hardware validation must cover the behavior affected by the release;
report it as pending if no board is available.

## Interactive simulator

The maintained interactive path is the ESP-GSP PC review console backed by the
native runtime. Start it from the repository root:

```sh
python3 tools/gsp_runtime_preview.py
```

For deterministic evidence, use `python3 tools/gsp_runtime_run.py --out DIR`.
Both commands build `sim/gsp`, attach the native runtime backend and run the
same ESP-GSP system scene that the firmware embeds. To inspect only the native
visual-listen page, pass `--native-preview`; it is a compatibility path for
device mirroring, not a second UI implementation.

## Repository hygiene

Build directories, component downloads, generated `sdkconfig`, logs, simulator
state, commands, and screenshots are ignored. The glyph store and reviewed
browser goldens are intentional source artifacts and remain tracked.

Before committing:

```sh
git diff --check
git status --short
```

Do not mix a behavior change with a broad view extraction. Preserve public API,
the scene's paint order, the seam's call order, and memory placement, then let
regression evidence justify the refactor.
