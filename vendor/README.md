# Vendored upstream components

The framework changes four upstream code bases. They are carried here as
reviewed copies instead of being patched inside `managed_components` while
CMake configures. `cmake/mosaico_baseline.cmake` adds each directory to
`EXTRA_COMPONENT_DIRS`; a component there outranks a managed one of the same
name, so the component manager uses these copies and downloads nothing for
them. Products get them through the same include; `esp_claw_runtime` only
with `MOSAICO_WITH_ESP_CLAW`, and only the component directories the baseline
lists.

| Directory | Upstream | Framework changes |
| --- | --- | --- |
| `espressif__esp_xiaozhi` | esp-iot-solution `components/esp_xiaozhi` at git `ad93efba5bdae662a7cffaff1fc113b7fa7bf393` (manifest 0.2.0) | Audio generation fences, base MAC plus one, activation wait limits, bounded WebSocket and UDP sends, authenticated UDP probes, session-scoped MCP worker and duplicate suppression, streamed JPEG uploads and task reclamation |
| `espressif__mcp-c-sdk` | esp-iot-solution `components/mcp-c-sdk` at git `ad93efba5bdae662a7cffaff1fc113b7fa7bf393` (manifest 2.2.0) | Strict primitive and integer validation, owned defaults (including zero, false and empty strings), PSRAM-preferred tool and property descriptors, PSRAM worker stacks and task reclamation via `mosaico_task` |
| `espressif__mqtt` | ESP Component Registry `espressif/mqtt` 1.0.0 (sources only) | With `MOSAICO_MQTT_TASK_STACK_IN_PSRAM` (a CMake option, compile definition set by `cmake/mosaico_idf_compat.cmake`), the worker stack is in PSRAM and reaped by `mosaico_task` |
| `esp_claw_runtime` | github.com/espressif/esp-claw at git `fa8cc8b4889087b8508f082031c2af09aa5635c7` (master, 2026-08-28): its portable `components/` and `application/edge_agent/components/{app_config,http_server}` | The management server listens on port 8080 (control port 32770, five sockets) beside the board's portal and asks the framework to authorize every API, file and WebIM request (pairing); the WebIM socket authorizes before the upgrade and bounds a frame to 4 KiB; configuration in the `claw_app` NVS namespace, no compiled-in Wi-Fi network and an empty HTTP allowlist (the agent's HTTP capability reaches no host until one is allowed); `app_claw` leaves the board's audio, display and hardware to `mosaico_board`; SNTP is left to its owner; Lua storage reports space through `claw_paths` |

Each directory holds `mosaico.patch`, the complete difference from the
pristine upstream release (tests, examples and documentation are not
carried). Nothing else in the copy differs from upstream, with one generated
exception: ESP-Claw's WebUI bundle
(`application/edge_agent/components/http_server/frontend_source/dist/index.html.gz`)
is built from the patched sources. To regenerate, copy the frontend tree to
a temporary directory, run `pnpm install --frozen-lockfile`, `pnpm typecheck`
and `pnpm build` there, then run the following from the repository root.

```sh
python3 tools/patch_claw_web.py "$TEMP_FRONTEND/dist/index.html.gz" \
  vendor/esp_claw_runtime/application/edge_agent/components/http_server/frontend_source/dist/index.html.gz
```

The bootstrap adds browser authorization and the inline provider selector.
The same channel form is used by the wizard and the settings page.
The lock records the generated content, modified UI inputs and original
upstream archive. `esp_claw_runtime/mosaico.patch`
carries no timestamps, so regenerating it from the same trees gives the same
file.

## Upgrading one

1. Fetch the new upstream release into a scratch directory.
2. Apply `mosaico.patch` there (`patch -p1`), resolve rejects, and review the
   result against the upstream changes.
3. Replace the directory's sources with the result, keeping this repository's
   `CMakeLists.txt` edits (`mosaico_task` in the requirements) and
   regenerate `mosaico.patch` with `diff -ruN pristine vendored`.
4. Update the table above, `THIRD_PARTY_NOTICES.md`, reconfigure (the
   dependency lock records the new version), and run the simulator checks, the
   firmware build and a voice session on hardware.
