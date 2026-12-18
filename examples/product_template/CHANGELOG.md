# Changelog

## Unreleased

## 3.1.0 — 2026-10-30

- Include default system services in the 260 KiB internal-RAM estimate and
  272 KiB static budget; retain the link-time budget check.

- Deliver scaffold 5 / ABI 3 for Framework 8.1, the retained 0.2.1 Recovery
  layout and default system reminder/countdown tools without product hooks.

## 3.0.0 — 2026-08-29

- Migrates generated products to scaffold revision 3 and Mosaico IDEA SDK
  compatibility `>=7.0.0 <8.0.0` while retaining product adapter ABI 2.
- Runs normal firmware from the 7 MiB `ota_0` partition and retains a separate
  factory recovery image, rollback metadata and a 1 MiB coredump partition.
- Gives ESP-Iris exclusive ownership of USB High-Speed, stages the recovery
  image during normal builds and starts device control after the live board UI.
- Adds isolated application/candidate build profiles; candidates use a distinct
  USB identity and remain pending for deliberate fallback-to-factory
  validation before a known-good application is reinstalled.
- Requires ESP-IDF 6.1 or newer for the generated product main component.
- Replaces routine application flashing with ESP-Iris recovery-mode OTA and
  records the normal-to-recovery-to-normal hardware evidence in `MIGRATION.md`.
- Disables raw project flash, erase, DFU, UF2, eFuse-write and merged-image
  actions at both the IDF CLI and generated-build-graph boundaries so they
  cannot overwrite retained recovery or bypass controlled provisioning.
- Raises the scaffold's static internal-RAM budget to 256 KiB, leaving a
  bounded product margin above the measured ESP-Iris-enabled framework image.
