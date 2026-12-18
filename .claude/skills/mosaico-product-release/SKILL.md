---
name: mosaico-product-release
description: Prepare and validate a versioned Mosaico product release with synchronized metadata, an isolated firmware build and matching device evidence. Use for an explicit release or version update.
---

# Mosaico product release

Use `docs/RELEASE-POLICY.md` in the selected framework for versioning and
publishing scope. Use the requested version, or derive the next SemVer from
the current version and the delivered changes.

1. Finalize the product's `Unreleased` notes and synchronize `product.version`,
   `PROJECT_VER` and its dated changelog section.
2. If the product declares fonts, run `.claude/skills/mosaico-font-regen/SKILL.md`.
   Review lock/configuration changes required by the selected baseline.
3. Prepare delivery changes and metadata together in the release commit.
   Resolve an existing split delivery according to the repository's history
   and the user's authorization; history rewriting is not a default step.
4. Run the isolated gate from the product root with ESP-IDF exported:

   ```sh
   MOSAICO_KEEP_PRODUCT_RELEASE_BUILD=1 \
     third_party/mosaico-idea-sdk/tools/test_product_firmware_release.sh .
   ```

   It builds the application from committed sources and checks it against
   the pinned esp-mosaico-utils Recovery bundle. Keep the printed release-source/build locations
   for the simulator checks and device acceptance belonging to this release.
5. Use `docs/recovery-first-workflow.md` for device acceptance with those
   retained artifacts. Record remaining hardware evidence if unavailable.
6. Report the version, provenance, checks and artifacts. Tags and pushes follow
   the publishing scope in the release policy.

Gate errors identify the failing metadata, input or artifact. Fix that cause
and rerun the affected check before repeating the full isolated build.
