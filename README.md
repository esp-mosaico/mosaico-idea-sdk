# Mosaico IDEA SDK (`mosaico-idea-sdk`)

ESP32-S31 reference firmware v0.9.4, a shared ESP-IDF system layer for
480×480 Mosaico IDEA products. ESP-GSP runs the same system scene on hardware and
in the simulator. Products provide ABI 3 scenes, content, data and callbacks.

## Start here

From the repository root, populate the pinned ESP-Iris and Recovery submodule.

```sh
git submodule update --init --recursive
```

Use the pinned IDF environment. Replace the example file with the files you changed.

```sh
python3 tools/check_dev.py --files tools/check_dev.py --list
python3 tools/check_dev.py --files tools/check_dev.py
python3 tools/gsp_runtime_preview.py
```

[Development setup and change map](docs/DEVELOPMENT.md) covers toolchain,
firmware builds and test selection. [Agent instructions](AGENTS.md) route
specific tasks.

## Maintained references

| Task | Guide |
| --- | --- |
| Framework ownership and threading | [Architecture](docs/ARCHITECTURE.md) |
| System UI and simulator checks | [GSP architecture](docs/GSP-UI-ARCHITECTURE.md), [parity gates](parity/README.md) |
| Start a product | [Product template](examples/product_template/README.md) |
| Reusable 2D, audio, media & utility components | [Reusable components](docs/REUSABLE-COMPONENTS.md), [Canvas app demo](examples/canvas_app_demo/README.md) |
| Product API and migration | [Product contract](docs/PRODUCT-FRAMEWORK.md), [migration](docs/PRODUCT-MIGRATION-480.md), [8.1 upgrade](docs/UPGRADING-8.1.md) |
| System timers and reminders | [Scheduler](docs/SCHEDULING.md) |
| Install or diagnose a device | [Recovery and ESP-Iris Gateway](docs/recovery-first-workflow.md) |
| Product startup and optional UI | [Setup and component selection](docs/SETUP-COMPONENTS.md) |
| Voice providers | [XiaoZhi](docs/VOICE-XIAOZHI.md), [ESP-Claw](docs/ESP-CLAW-INTEGRATION.md) |
| Performance and memory | [Hardware measurement](docs/PERFORMANCE-BASELINE.md), [SRAM rules](docs/SRAM-OPTIMIZATION.md) |
| Release and production | [Release policy](docs/RELEASE-POLICY.md), [Production security](docs/PRODUCTION-SECURITY.md), [Third-party notices](THIRD_PARTY_NOTICES.md) |

The build contract lives in the component manifests, committed dependency
locks, `sdkconfig.mosaico.defaults` and `partitions.csv`. Release history is
recorded in [CHANGELOG.md](CHANGELOG.md) and the tagged Git revisions.

## Reusable C11 components & host targets

Products and host simulators can link the standalone C11 components directly
(`mosaico_gfx`, `mosaico_canvas_font`, `mosaico_fonts`, `mosaico_audio`,
`mosaico_dsp`, `mosaico_jpeg`, `mosaico_zlib`, `mosaico_tz`, `mosaico_calendar`,
`mosaico_qr`, `mosaico_pixel`, and `mosaico_json.h`) via ESP-IDF `PRIV_REQUIRES`
or in one line on macOS/Linux via `cmake/mosaico_host_components.cmake`
(`mosaico::sdk_host`). Try the runnable 480×480 end-to-end demo:

```sh
cmake -S examples/canvas_app_demo -B build-canvas-demo
cmake --build build-canvas-demo
ctest --test-dir build-canvas-demo --output-on-failure
```

See [Reusable SDK Components](docs/REUSABLE-COMPONENTS.md) for the complete
component catalog, host CMake options, and PSRAM/SRAM rules.
