# Release and version policy

This policy applies to a versioned release or a baseline commit delivered to
products. Local development records pending work under `Unreleased` and uses
targeted checks and reusable build directories (`DEVELOPMENT.md`).

## Versioned delivery

- Use stable `X.Y.Z`: patch for compatible fixes, minor for compatible
  additions, major for breaking contracts or mandatory migration. The current
  metadata validators accept numeric components without leading zeros.
- Include delivery changes, synchronized versions and concrete changelog notes
  in the same release commit. Framework and product histories stay separate.
  Product versions synchronize `product.version`, `PROJECT_VER` and changelog;
  changed first-party component deliveries also update `idf_component.yml`.
- Finalize notes under `## X.Y.Z — YYYY-MM-DD` and leave `Unreleased` empty.
  Keep exact published headings; older tagged sections can point to
  `git show vX.Y.Z:CHANGELOG.md` for the full release notes.
  Review generated font inputs, dependency locks and downstream migration steps
  affected by the delivery. Update scaffold/compatibility fields when the
  selected framework contract requires it.

## Validation and publishing

Use one firmware entry point after finalizing the release commit:

```sh
# Framework: reference application and product template
./tools/test_firmware_builds.sh
# Standalone product: application pinned to its committed framework
third_party/mosaico-idea-sdk/tools/test_product_firmware_release.sh .
```

These commands include metadata, source provenance, toolchain, dependency,
configuration and flash-safety validation. Do not run the same validators
separately first. Both check every application build against the pinned
esp-mosaico-utils Recovery bundle (`migrate_to_utils_recovery.py
--check-build`); `--with-recovery` is still accepted and changes nothing. The
Recovery itself is esp-mosaico-utils' reviewed image and is never rebuilt
here.

Run the simulator tests and hardware checks affected by the change, using the
change map in `DEVELOPMENT.md`. Full UI/stress runs and rollback drills are
conditional tests, not requirements for every release. Device delivery uses
`recovery-first-workflow.md` and matching image/ELF/map artifacts; an OTA needs
a final healthy application status. Record unavailable hardware evidence.
Products pin the reviewed framework commit with their
`third_party/mosaico-idea-sdk` gitlink.

Commit messages are English. Tags are optional, follow the repository's tag
convention, and require release authorization. Push only within the user's
publishing authorization. A local review handoff does not request publishing.
