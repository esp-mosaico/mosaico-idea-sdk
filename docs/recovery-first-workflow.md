# Device updates and retained Recovery

The application runs in `main_app` (subtype `ota_0`). The `vibe_mode` (`app/test`) partition keeps the
esp-mosaico-utils Recovery: a reviewed prebuilt image, never built here, pinned
with ESP-Iris and the `mosaico.py` tooling through the
`third_party/esp-mosaico-utils` submodule. Updates, status, logs, crash evidence
and Recovery transitions go through ESP-Iris via the root `mosaico.py`
launcher, which runs this workspace's own Gateway. Keep raw serial closed while
a Gateway owns USB.

## Flash layout

`partitions.csv` is `mosaico-retained-test-2m-v2`. The first five rows
belong to the Recovery and must match its
`mosaico-tools/recovery/partitions.csv` byte for byte; the
build (`mosaico_add_recovery_image()`) and the tests check that.

| Partition | Offset | Size | Owner |
| --- | --- | --- | --- |
| `otadata` | `0x9000` | 8 KiB | Recovery: boot selection |
| `phy_init` | `0xb000` | 4 KiB | Recovery |
| `sysmeta` | `0xc000` | 80 KiB | Shared: ESP-Iris state, OTA target, update result |
| `vibe_mode` | `0x20000` | 1.75 MiB | Recovery image (`app/test`) |
| `coredump` | `0x1e0000` | 128 KiB | Crash evidence (a full dump measures about 32 KiB) |
| `nvs` | `0x200000` | 64 KiB | Application settings, Wi-Fi credentials |
| `main_app` | `0x210000` | 7 MiB | Application |
| `model` | `0x910000` | 384 KiB | Wake-word models |
| `font` | `0x970000` | 3.63 MiB | Conversation font |
| `product_assets` | `0xd10000` | 2.94 MiB | Product assets |

The build checks the packed WakeNet image against `model` and seals its
SHA-256 into the application. System Update requires that exact image, and
the application checks it before enabling local wake. The build also checks
the conversation font catalog against `font`. Compare the live layout and
resources with the new build before selecting an update. A changed table or
resource requires [System Update](#partition-table-or-resource-changes) or
[controlled migration](#first-provisioning-or-migration).

The application keeps ESP-Iris state in `sysmeta`
(`CONFIG_ESP_IRIS_NVS_PARTITION_NAME="sysmeta"`) so the Recovery reads the
same crash-loop record and OTA target. It reports the Recovery's System Update
result through its inventory provider (`CONFIG_ESP_IRIS_SYSTEM_INVENTORY=y`).
The Recovery aborts at boot if `nvs` or `sysmeta` cannot be initialized, so
never leave foreign bytes in either range.

## Build only the artifact needed

```sh
RUNNER=skills/idf-low-noise-build/scripts/idf_low_noise_build.py
python3 "$RUNNER" --project . doctor
python3 "$RUNNER" --project . build
```

`mosaico.py` uses `build/`. It builds before installing unless `--skip-build`
is given. Build with the framework's pinned ESP-IDF (see
[DEVELOPMENT.md](DEVELOPMENT.md#toolchain)); the build refuses another one.
`iris app-update` requires the board's live Recovery to satisfy the pinned
`product_contract.json` minimum version (`0.3.0`, or an explicit
`--recovery-version`), or a host record of that version verified on the board.
Reviewed Vibe Mode bundles (currently `0.5.1+`) are fetched, SHA-256 verified,
and cached automatically by `esp-mosaico-utils`' multi-source Recovery feed
(`mosaico_cli.recovery_feed`, overrideable via `MOSAICO_RECOVERY_DIR`,
`--recovery-bundle`, or `--offline`). Application-only OTA resolves the OTA0
subtype. SystemUpdate requires the `main_app` label; framework and scaffold
tables use it at the same address and capacity. Existing `ota_0` tables can
transition through a SystemUpdate bundle whose target uses `main_app`. Bundles
declare `minimum_recovery_version` from `product_contract.json` (`0.3.0`). A
versioned release uses the command in
[Release policy](RELEASE-POLICY.md); it checks each application against the
reviewed Recovery bundle with `tools/migrate_to_utils_recovery.py --check-build`.

## Query before every device operation

```sh
python3 mosaico.py iris list --details
python3 mosaico.py iris status
```

Use the board's Device ID/MAC as identity. Ports and USB product names change
across reset. Record Device ID, Boot ID, mode, running partition, firmware
identity and health before a mutation. If a mutation times out or reports an
unknown outcome, inspect live status and the operation record before deciding
whether it is safe to retry. `python3 mosaico.py iris crash --archive` keeps
and decodes a retained core dump.

The application, the Recovery and the Gateway all come from the one
`third_party/esp-mosaico-utils` pin. Move the pin as a whole. Afterwards,
reconfigure (the `esp_iris` lock entry is a local path), rebuild and run the
`--check-build` plan check. A new Recovery bundle also needs a board that hands
over to it and back cleanly before the reviewed-bundle record in
`tools/test_migrate_to_utils_recovery.py` moves. A Gateway compatibility
rejection means checking the firmware declarations (role 1, contract
`esp-mosaico/v2`, board `esp-mosaico`, layout
`mosaico-retained-test-2m-v2`, ABI 2), not swapping the host client. The
raw CLI is
`third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris/tools/esp_iris.py`.

## Routine application update

```sh
python3 mosaico.py iris app-update [--skip-build] [--device-id DEVICE_ID]
```

This updates only `main_app`, through the Recovery, and requires the device's
partition table to equal the build's. Success requires the same Device ID, a
new Boot ID, the build's ELF SHA-256 and a healthy application. Upload
completion alone is insufficient.

For release acceptance, install the retained release build's own artifacts;
`mosaico.py` reads only `<project>/build`. Keep a Gateway running
(`python3 mosaico.py iris run`), take its URL from
`python3 mosaico.py --json iris status`, and pass the same preconditions
`mosaico.py` sends: the pinned Recovery version and the SHA-256 of the build's
partition-table sector padded to 4 KiB.

```sh
IRIS=third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris/tools/esp_iris.py
APPLICATION_BUILD=/path/to/retained/build-application
TABLE_SHA256=$(python3 -c 'import hashlib,sys; d=open(sys.argv[1],"rb").read(); print(hashlib.sha256(d.ljust(4096,b"\xff")).hexdigest())' "$APPLICATION_BUILD/partition_table/partition-table.bin")
python3 "$IRIS" ctl --url GATEWAY_URL ota DEVICE_ID "$APPLICATION_BUILD/APP.bin" \
  --elf "$APPLICATION_BUILD/APP.elf" \
  --map "$APPLICATION_BUILD/APP.map" \
  --execution-mode recovery --wait --interval 0.5 \
  --preconditions-json "{\"recovery_version\": \"0.5.1\", \"partition_table_sha256\": \"$TABLE_SHA256\"}"
python3 "$IRIS" ctl --url GATEWAY_URL --json status DEVICE_ID
```

Keep a saved known-good build for the same layout before a release install.

## Partition table or resource changes

```sh
python3 mosaico.py iris system-update [--skip-build]
```

The `system-update-bundle` target includes the partition table, application
and conversation font. It adds `model` when local wake is enabled
and `product_assets` when the product declares assets. The pinned Recovery
accepts eight components per bundle. Confirm the result through the
application's inventory.

## First provisioning or migration

Use `tools/migrate_to_utils_recovery.py` for a blank board or for a board that
is not yet on this layout, including the framework's former `1m-v1` layout and
the legacy single-factory layout. It writes in ROM download mode, so all three
resource partitions are written together.

1. Build the application, then inspect the plan:

   ```sh
   python3 tools/migrate_to_utils_recovery.py --application-build build --check-build
   ```

2. Query the owning Gateway and release only the selected Device ID; keep
   other projects and devices running. Confirm the exact endpoint is idle and
   released. Enter ROM download mode on that board and verify its live MAC
   before binding the port. A port previously used by another board is not
   proof of identity.
3. Migrate:

   ```sh
   python3 tools/migrate_to_utils_recovery.py --application-build build \
     --port /dev/cu.usbmodemEXACT --expected-mac 12:34:56:78:9a:bc \
     --acknowledge-first-provision
   ```

   The tool backs up the live partition table, NVS and otadata, then decides
   what to erase from the live layout:
   - The same `mosaico-retained-test-2m-v2` layout: only `otadata` is cleared;
     `sysmeta` and `nvs` stay.
   - Another application layout with the same Recovery prefix: `otadata` is
     cleared. `nvs` is also erased, and the old NVS copied in, unless it is
     already at `0x200000/0x10000`.
   - The previous `mosaico-retained-recovery-2m-v1` prefix (`factory`,
     `app/factory`): add `--allow-layout-migration` to approve the Recovery
     boot-contract transition. Its retained geometry must match exactly;
     `sysmeta` and `coredump` stay, and an application `nvs` already at
     `0x200000/0x10000` is kept in place. Only `otadata` is cleared in that case.
   - `1m-v1`, legacy or blank: `0x9000–0x20000` and `0x1e0000–0x210000` are
     erased, and the old NVS (Wi-Fi credentials, settings) is copied to the new
     `nvs`. NVS pages do not encode their flash offset. `--fresh-nvs` starts
     empty instead.

   It then writes the reviewed Recovery bundle verbatim (bootloader, initial
   otadata, Vibe Mode Recovery, each checked against its manifest), `model`,
   `font`, `product_assets` and, last, this build's partition table. The
   device MAC is re-read before every erase and the write. The tool never
   erases the whole flash and never writes the application. A blank table
   also needs `--allow-blank-device`. An unknown layout needs
   `--allow-layout-migration` and is for disposable hardware or a reviewed
   data migration. Secure boot or flash encryption needs a separately reviewed
   manufacturing process; do not bypass the refusal. Evidence under
   `.codex-runs/migrate-to-utils-recovery/` includes a private NVS backup.

4. The tool hard-resets the board into the Recovery. Require the same Device
   ID and Recovery mode (`python3 mosaico.py iris list --details`). Then run
   `python3 mosaico.py iris app-update`. It installs only after the live
   Recovery reports the `ota` capability and the pinned bundle's version, and
   it records that verification for later updates. Require another new Boot
   ID and a healthy application.

IDF's `flasher_args.json` bypasses the retained Recovery's update and boot
contracts. The project CLI (`idf_ext.py`) and the generated Ninja guards
refuse flash/erase, DFU, UF2, aggregate images, eFuse writes and
`mosaico-flash` (the earlier BSP bundle's USB flash action). Never pass that manifest to esptool or another flasher.

## Rollback diagnostics

Exercise fallback only when changing boot, OTA, health acceptance or Recovery
behavior. In a disposable build outside the repository, disable
`CONFIG_MOSAICO_IRIS_AUTO_ACCEPT`. The normal SDK configuration gate rejects this
setting intentionally; use a reviewed diagnostic verifier that requires manual
acceptance and the unchanged 90-second deadline while retaining every other
configuration and memory check. Do not weaken the production gate. Install only
the explicitly identified diagnostic image; the install reports that healthy
acceptance was not observed. The unaccepted image rolls itself back
`CONFIG_MOSAICO_IRIS_ACCEPT_DEADLINE_S` (90) seconds after boot: require the
same Device ID, a new Boot ID and Recovery mode. Then reinstall the known-good
application and require another new Boot ID and a healthy application. The
same deadline returns any new image whose start-up fails before acceptance. `python3 mosaico.py iris test
enter-recovery` checks the normal-to-Recovery transition without an update.

There is one application slot: fallback enters the Recovery and cannot restore
overwritten application bytes. This diagnostic is not part of normal
development or every release.
