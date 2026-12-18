# Upgrade a product to Framework 8.1

Framework 8.1.0 keeps product ABI 3, scaffold 5 and contract revision 1. It adds
default system countdowns, six saved reminders and nine XiaoZhi tools. New
projects receive them automatically; existing products do not copy Pillowstar
sources or add a background timer task. The new scheduler APIs require 8.1.0.

## Pin the complete baseline

Save any product or submodule edits before changing the selected baseline.
From the product repository, once the release is available on its remote:

```sh
git submodule update --init -- third_party/mosaico-idea-sdk
git -C third_party/mosaico-idea-sdk fetch --no-recurse-submodules origin tag v8.1.0
git -C third_party/mosaico-idea-sdk checkout --detach v8.1.0
git -C third_party/mosaico-idea-sdk submodule sync --recursive
git -C third_party/mosaico-idea-sdk submodule update --init --recursive
```

Commit the framework gitlink, refreshed `dependencies.lock` and the product's
version/changelog together. Keep the native compatibility family
`>=0.9.0`, scaffold 5 and ABI 3; the exact gitlink supplies the new APIs.
Use the portable repository URL in `.gitmodules`, never a developer's local
absolute path. A normal build must use the committed submodule. Joint work on
a sibling checkout is an explicit development override only.

Products on Framework 7 or earlier must first follow
[the native product migration](PRODUCT-MIGRATION-480.md): update the manifest,
scene composition, entry glue, CMake, sdkconfig defaults, partition table and
lock as one change. Changing only a compatibility string does not migrate a
product. The product template is version 3.1.0.
Its static internal-RAM estimate is 260 KiB, with a 272 KiB budget for the
default service baseline. Review existing products against their linked memory
report and keep their budget checks enabled.

## Adopt the system service

- Remove product registrations for `self.reminder.*` and `self.timer.*`.
  `CONFIG_MOSAICO_SYSTEM_SCHEDULER=y` registers them on every fresh MCP engine,
  including when the product has no registration hook. During a staged
  migration, `CONFIG_MOSAICO_SYSTEM_SCHEDULER=n` retains an older product's tool
  implementation; the public scheduler API remains available.
- Include `mosaico_scheduler.h`. UI/product callbacks may start, pause, resume
  or cancel the default countdown, add/cancel reminders and read snapshots.
  Worker tasks use the copied submit/poll/abandon mailbox. See
  [the API and tool contract](SCHEDULING.md) for examples, limits and ownership.
- Enable the product's synchronized local clock for calendar reminders and
  durable relative reminders. The monotonic system countdown also works
  offline. Keep product-specific scene/sleep actions in the product.
- Import an old compatible reminder table once with
  `mosaico_rt_reminder_import()` from a serialized product callback. The
  independent checked `mosaico/schedule` record takes precedence, including
  after all tasks have been cancelled. Retain legacy state layout for existing
  settings migrations; do not erase NVS to enable the feature.

New sdkconfig files use a 30-second initial speech limit. An existing cache
that explicitly sets `CONFIG_MOSAICO_WAKE_ENDPOINT_MAX_TURN_MS=10000` retains
that value. Change it to 30000 or remove only that assignment from the selected
build's sdkconfig and reconfigure. Keep unrelated settings and build caches.
The three-second no-speech guard and early silence endpoint remain active.

## Build and install

Use the reviewed IDF commit recorded in the framework's Environment contract.
After committing the product and its pin, run its isolated release check:

```sh
MOSAICO_KEEP_PRODUCT_RELEASE_BUILD=1 \
  third_party/mosaico-idea-sdk/tools/test_product_firmware_release.sh .
```

Recovery 0.2.1, Gateway and ESP-Iris come from the same pinned utils submodule.
Compare the live partition table and resources before choosing an install.
Application-only OTA requires identical layout/resources. Older `ota_0` labels
or resource layouts may require a SystemUpdate with `main_app`, application and
font/resources; preserve settings and use the
[Recovery workflow](recovery-first-workflow.md). Do not use raw project flash.

For functional acceptance, use real speech to create multiple reminders in one
utterance, check each saved deadline and spoken content, and confirm the voice
UI exits after every notification. Test pause/resume and storage restoration
where a product exposes them. A 15-second system countdown is a separate case.
Host tests cover batch rollback, cancellation, wraparound, legacy import,
default MCP registration and response/follow-up ownership. External-device
execution needs its own connected-device test.
