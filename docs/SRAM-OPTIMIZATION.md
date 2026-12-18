# SRAM optimization and qualification

The [XiaoZhi hardware diagnostics](VOICE-XIAOZHI.md#hardware-diagnostic-profiles)
include a separate 32 KiB reserve experiment for dedicated voice builds.
The shared profile keeps the 48 KiB reserve.

Use PSRAM for ordinary owned data and internal SRAM for the paths that require
it. Requalify memory placement under the product's concurrent hardware workload.

## The GSP UI

- The render and decode task stacks stay in PSRAM. Flash and mmap calls from
  PSRAM-stack tasks use the dispatcher initialized before the UI.
- Keep the presenter's partition buffer in internal RAM. The TE compose
  buffers live in PSRAM.
- The ESP-SR allocation wrapper sends large untyped front-end allocations to
  PSRAM first. Inspect `mosaico_wake_sr_alloc.c` before changing its threshold.
- USB CDC FIFOs and endpoints must fit an ESP-Iris frame. Recovery owns the
  buffers used during installs.

Performance telemetry is disabled in ordinary firmware. The opt-in
`sdkconfig.perf.defaults` profile logs internal heap after startup steps,
the first `MEM` report 20 seconds after boot, then heap samples every 60 seconds
and task stack tables every 10 minutes. Both cores pause while the task table
is sampled. Use the duration shown in the report to account for this pause.

To find who holds internal RAM, build a diagnostic with `CONFIG_HEAP_USE_HOOKS`
and record `esp_heap_trace_alloc_hook()` calls (size, caps, task and the code
addresses on the stack, which on the S31 lie between `_text_start` and
`_text_end`, not in `SOC_IROM`); that is how the ESP-SR ring was found.

## Placement rules

- `MALLOC_CAP_8BIT` alone is not a PSRAM request: it takes internal RAM
  whenever a large enough block is free. Name the memory type.
- Every new internal allocation states its size and lifetime, its DMA, ISR or
  cache-off requirement and its failure cleanup. Prefer explicit PSRAM for
  ordinary owned data; do not add an internal fallback merely to conceal an
  allocation failure. Document reallocation ownership, concurrent teardown and
  external-stack callback paths.
- The shared profile disables IPv6 and sends generic allocations of 256 bytes
  or more to PSRAM; the task-only Opus buffers request PSRAM explicitly. It reserves 48 KiB of internal memory for
  capability-constrained users: an allocation policy, not 48 KiB of static use.
  Code that needs DMA, low-latency Wi-Fi/audio access or cache-disabled
  execution requests the internal capabilities explicitly.
- Keep DMA/ISR data, ISR-accessible synchronization, FreeRTOS TCBs, USB buffers
  and the 6 KiB factory-reset stack internal. Do not reduce Wi-Fi or USB buffer
  counts or task stacks without workload and stack measurements, and keep the
  Wi-Fi host and remote-radio profiles separate.
- Do not externalize task stacks globally: the whole lwIP, event, timer, NVS,
  OTA, MMU and sleep callback chain would need an audit. `esp_event` loops in
  PSRAM (`ESP_EVENT_LOOP_IN_EXT_RAM`) stay forbidden: an IRAM ISR post still
  reads the loop object. Moving the heap functions out of IRAM needs every
  cache-disabled ISR allocation and free audited (the pinned SPI master frees
  from its ISR). Keep flash auto-suspend off and timer, system and flash code in
  IRAM until the flash (JEDEC `c8:4018`) passes suspend qualification with a
  concurrent-erase test. Do not move a prebuilt library's tables (such as the
  DSP ones) on symbol names alone.
- An opt-in NimBLE product keeps its dynamic host objects and ACL/event/MSYS
  pools external, but its host task stack internal when callbacks can persist
  bonds through NVS. `verify_sdkconfig.py --allow-product-nimble` also allows
  enabling `CONFIG_BT_NIMBLE_ROLE_OBSERVER` (and `CONFIG_BT_CTRL_BLE_SCAN` where
  declared) for passive/active BLE scanning while keeping the same PSRAM-pool,
  Core 0, single-connection and Secure Connections contract; and it admits one
  HOGP subprofile: HID, Battery and Device Information together, one HID
  instance/report, Battery Level notification, PnP ID and exactly three CCCDs.
- A task created with `xTaskCreateWithCaps()` must not delete itself with
  `vTaskDeleteWithCaps(NULL)`: this IDF creates a temporary internal cleanup
  task for that and aborts if the allocation fails. Park with
  `vTaskSuspend(NULL)` and let an owner delete the task, or hand it to the
  `mosaico_task` reaper (internal queue and TCB, PSRAM stack). The final link
  wraps `vTaskDeleteWithCaps()` so self-deletion goes to the reaper; keep the
  eager board start-up initialization and the final-link check, or an upstream
  worker such as `esp_http_server` restores the unsafe path.
- Changing a default is not enough: inspect the generated header and the final
  map. Requalify a product after changing its dependencies, callback chains or
  external-memory placement.

## External BSS and noinit stay disabled

`board_start.c` and `board_prov_dns.c` refuse
`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`; external noinit is disabled
separately. With XIP, the pinned IDF linker script fails:

```text
ld:sections.ld:1300 cannot move location counter backwards
```

`_rodata_reserved_end` is assigned before `.rodata_wlog_debug` and
`.rodata_wlog_verbose` in `.flash.rodata_noload`, and `.ext_ram.dummy` then
tries to move the shared DROM/PSRAM cursor back to it. A diagnostic cursor
change links, but it is not an accepted IDF fix. Independently, external BSS
reproduced watchdog restarts (`ESP_RST_WDT`) in the full framework with XIP on
and off; the cause is not identified. Startup (`esp_psram.c`) excludes only
the section's size from the first heap mapping, so a workaround that shifts
BSS across a page must be checked against every occupied range, its physical
MMU pages, BSS zeroing and every registered heap. A link or a single boot is
not qualification.

Enabling it needs the hardware matrix A (XIP on, BSS off), B (on/on), C
(off/off) and D (off/on), with the unpatched B failure preserved and any
workaround labelled as an experiment, and then the acceptance below.

## Flash layout and embedded GSP bundle compression

- **Custom application-region split (`0x210000..0x1000000`)**: The retained
  Recovery fixes only the first five rows (`0x9000..0x200000`) and the
  framework keeps `nvs` fixed at `0x200000:0x10000` so credentials survive
  updates. Products may resize `main_app` (64 KiB aligned at `0x210000`) and
  repack `model`, `font`, and `product_assets` within the remaining 13.94 MiB
  (`0xDF0000`) as long as `product.json` budgets stay within each partition and
  devices upgrade via a full System Update `.irisfw` (not `--app-only`).
- **Compressed embedded GSP bundle (`MOSAICO_GSP_COMPRESS_BUNDLE=ON`)**:
  Opt-in per product (default `OFF`). Compresses `mosaico_system.app.gspb` into
  a `GSPZ` zlib stream (`tools/mosaico_compress_gsp_bundle.py`, round-trip
  verified at build time) and inflates it bit-for-bit into 64-byte-aligned
  PSRAM at UI startup using ROM miniz `tinfl_decompress` (with the
  `tinfl_decompressor` state heap-allocated in PSRAM and freed immediately,
  leaving `board_gsp_start_task`'s 12 KiB stack untouched). Under
  `CONFIG_SPIRAM_RODATA`, this saves ~1 MiB of flash at the cost of only the
  compressed payload size (~135 KiB) in net PSRAM.

## Measurement

Measure static internal code, initialized data and BSS separately from dynamic
internal free, minimum and largest block, PSRAM free, minimum and largest block
and each task's stack high-water mark. Never report total free heap as SRAM
savings, and do not add static savings to free-heap gains. PSRAM also holds the
XIP image. Largest-block minima are minima of the logged samples, so also sample
the allocation-heavy transitions.

Framework and product builds run `mosaico_memory_check`: generated
configuration verification, ELF section overlap checks and
`build/memory-report.json` with per-archive internal code and external BSS
(`python tools/report_memory.py --build-dir build --output build/memory-report.json`
in the pinned IDF environment). ELF addresses cannot prove physical-page
exclusivity or heap registration safety. Product manifest budgets are a separate
gate.

## Acceptance

- Internal free and lifetime minimum at least 32 KiB, largest internal block at
  least 24 KiB, adequate task stack margins, and no corruption,
  crash, watchdog or repeatable regression. Inspect the reset reason even when
  the Gateway reports `crash_count=0`.
- An experimental configuration needs at least 20 **power-on** boots with
  repeated association; a software restart is not a cold power cycle.
- A candidate needs one hour of concurrent display, voice and network activity
  with the panel lit: first provisioning and reconnect, TLS/MQTT, wake,
  continuous dialogue and interruption, scrolling, NVS saves, Gateway, an
  update and a factory reset, with Flash erase/write while display and
  networking run. Record boot IDs, image hashes, the workload, its duration,
  resets and stack margins from one boot's telemetry; startup samples before
  20 s do not count. Keep captures with NVS data private.
- Compare performance, size and RISC-V save/restore optimizations
  independently; link savings alone do not justify a slower profile. Revert
  failing optimizations. Any scenario not recorded is pending.

References: [ESP-IDF S31 RAM usage](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s31/api-guides/performance/ram-usage.html)
and [Espressif Techpedia RAM reduction](https://docs.espressif.com/projects/esp-techpedia/en/latest/esp-friends/advanced-development/performance/reduce-ram-usage.html).
Techpedia's figures are suggestions for experiments, not this board's
measured savings.
