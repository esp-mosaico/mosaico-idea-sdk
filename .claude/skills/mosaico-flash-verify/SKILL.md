---
name: mosaico-flash-verify
description: Operate and verify ESP32-S31 Mosaico hardware through ESP-Iris and the esp-mosaico-utils Recovery, including status/log/control/restart/screen/update/crash evidence, optional rollback diagnostics, and controlled first provisioning or migration.
---

# Operate and verify Mosaico hardware

Resolve the active framework and device project. Use the matching section of
`docs/recovery-first-workflow.md` in that framework:

- Query before every device operation: device identity, status and unknown outcomes.
- Routine application update: application installs, including release acceptance.
- Partition table or resource changes: System Updates.
- First provisioning or migration: blank boards and boards on an older layout.
- Rollback diagnostics: only when changing boot/OTA/recovery behavior.

Older framework versions name these sections differently; follow the headings
in the pinned framework's guide.

The guide owns commands and acceptance criteria. Use artifacts from the
selected development build or, for release acceptance, the retained isolated
release build. Report device identity and the observed result.
