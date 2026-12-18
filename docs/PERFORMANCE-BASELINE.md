# Hardware performance measurement

Use the pinned ESP-IDF environment and a dedicated diagnostic build:

```sh
RUNNER=skills/idf-low-noise-build/scripts/idf_low_noise_build.py
python3 "$RUNNER" --project . build --build-dir build-perf \
  -D MOSAICO_SDKCONFIG_OVERLAYS=sdkconfig.perf.defaults
```

The profile enables INFO logging, heap/stack telemetry and the automatic
gesture suite. The suite in `board_perf_gsp.c` reports GSP render/present
counters and frame intervals. Measure moving frames separately from idle
periods: GSP presents only when the picture changes. Use the current build
and product's scenes for qualification.

The [display transport](ARCHITECTURE.md#display-transport) uses two PSRAM
compose buffers and starts each push at a panel TE edge. Measure transfer,
composition and display cadence separately. The public
`mosaico_board_get_metrics()` currently reports timing unavailable with GSP.
Use the diagnostic counters rather than the legacy aggregate metrics mask.

For a performance-sensitive delivery, record the exact build, toolchain,
sdkconfig, image/partition headroom, ELF static SRAM and sustained dynamic
memory and stack minima. Exercise gestures, provisioning, TLS, wake, TTS
and follow-up as applicable. Inspect event drops and tearing.
[SRAM rules](SRAM-OPTIMIZATION.md) define the memory and concurrency checks.
