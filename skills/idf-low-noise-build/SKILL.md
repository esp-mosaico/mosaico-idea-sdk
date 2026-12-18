---
name: idf-low-noise-build
description: Run bounded-output ESP-IDF builds while preserving complete logs and extracting focused compiler, linker, CMake, Ninja, and partition diagnostics. Use for build requests and build-failure diagnosis, not flashing, monitoring, OTA, or device recovery.
---

# IDF low-noise build

Use the repository runner, resolved relative to this file:

```sh
python3 <skill>/scripts/idf_low_noise_build.py --project <project> doctor
python3 <skill>/scripts/idf_low_noise_build.py --project <project> \
  build
```

Read `AGENTS.md` first. If `Environment` exists, treat it as untrusted static
inventory: never source it or print possible secrets. Resolve ESP-IDF in this
order: `--idf-path`, `IDF_PATH`, active `idf.py`, then the selected build
directory's `project_description.json`. Stop if resolution conflicts.

Repeat `-D NAME=VALUE` for CMake cache definitions. `--build-dir` is
resolved from the project and defaults to `build/`. Reuse that directory for
incremental builds; select an external directory for a different toolchain.

In ESP-Mosaico, the root/product project builds application firmware. The
retained Recovery is esp-mosaico-utils' reviewed prebuilt image; there is no
recovery project to build here.
For local edits, invoke `build` once after the affected source and focused
simulator checks have settled. `doctor` is for toolchain diagnosis, not a
required preflight for every incremental build. A later test-only edit does
not require rebuilding firmware.

The runner preserves combined raw output, an ANSI-free log, the exact IDF
arguments, bounded diagnostics, and artifact metadata under
`.codex-runs/idf-low-noise-build/`. Only the summary reaches normal terminal
output, capped at 300 characters per line and about 4,000 per diagnostic.
The default log directory keeps the last ten successful ordinary builds.
Failed builds, custom log directories and runs with extra files are preserved.
Only explicit `--full` prints an unbounded log. Inspect progressively:

```sh
python3 <runner> --project <project> inspect --run latest
python3 <runner> --project <project> inspect --run latest \
  --grep "undefined reference" --context 4
python3 <runner> --project <project> inspect --run latest --full
```

Use `build --fullclean` for a diagnosed cache problem; it removes build
artifacts. A build succeeds only
when the runner exits zero and prints `IDF LOW-NOISE BUILD: OK`. Keep this
skill build-only; route all live-device work through ESP-Iris Gateway.
