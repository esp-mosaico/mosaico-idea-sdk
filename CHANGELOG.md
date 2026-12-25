# Changelog

## Unreleased

## 0.9.4 — 2026-12-25

Sustained ESP32-S31 streaming audio/Wi-Fi hardening, best-RSSI multi-AP association, and multi-Wi-Fi priority management APIs verified on hardware:

- **Multi-Wi-Fi profile management & best-RSSI association (`mosaico_board_product.h`, `board_network.c`, `board_prov_scan.c`, `board_vibe_shared.c`)**:
  - Added multi-network `sysmeta` storage, remembered-list enumeration, priority promotion, and per-SSID forget APIs matching Vibe Mode.
  - Enforced `WIFI_ALL_CHANNEL_SCAN` + `WIFI_CONNECT_AP_BY_SIGNAL` on both new and existing stored STA credentials so multi-AP enterprise/mesh SSIDs always associate with the strongest nearby BSSID instead of stalling on a distant weak AP.
  - Added ESP32-S31 STA HT (`11b/g/n`) protocol cap for low-jitter streaming throughput and logged connected AP channel, RSSI, and BSSID on `IP_EVENT_STA_GOT_IP`.
- **Zero-stutter I2S/ES8311 audio & native 16 kHz stream fast path (`board_product_audio.c`, `board_audio.c`, `mosaico_audio.c`)**:
  - Raised `mosaico_paudio` priority (`6 → 8` on Core 0) with a `>45 ms` I2S period-gap diagnostic guard, moved the `2.5 KiB` stereo play buffer to internal RAM (with PSRAM fallback), and added a bounded 5×20 ms retry loop in `set_speaker_mute_locked()` for shared I2C0 contention with BMM150.
  - Added a direct `memcpy` fast path in `mosaico_audio_stream_write_resample()` for native `16000 Hz` mono PCM streams to minimize audio mutex hold time.
- **Native ESP32-S31 Wi-Fi/AMPDU sdkconfig verification (`tools/verify_sdkconfig.py`)**:
  - Updated `verify_sdkconfig.py` to permit higher native ESP32-S31 `CONFIG_ESP_WIFI_*` RX/TX buffer profiles and bounded `AMPDU_RX` (`RX_BA_WIN` in `2..16`) while retaining strict bounds checking and legacy ESP-Hosted S3 NimBLE guards.
- **Host simulator & regression tests**: Updated `sim/network_host/esp_wifi_types.h`, `sim/test_network_owner.c`, and `sim/test_board_store.c` (`mosaico_network_owner_test`, `mosaico_audio_test`, `mosaico_board_store_test`, `iris_sdkconfig`, and `test_product_tooling.py` 153/153 pass).

## 0.9.3 — 2026-12-24

Vibe Mode `sysmeta` Wi-Fi credential sharing, full-NVS boot resilience, and direct in-app Wi-Fi Settings APIs verified on ESP32-S31 hardware:

- **Vibe Mode shared `sysmeta` Wi-Fi inheritance & full-NVS hardening (`board_network.c`, `board_store.c`, `board_vibe_shared.c`, `board_start.c`)**:
  - Proactively checks `nvs_get_stats("nvs")` before `esp_wifi_set_config()` and falls back cleanly to `WIFI_STORAGE_RAM` with blank-STA PMK cache invalidation so a full default `nvs` partition (`ESP_ERR_NVS_NOT_ENOUGH_SPACE`) neither aborts Wi-Fi startup nor triggers `libnet80211` `reason=15 (4WAY_HANDSHAKE_TIMEOUT)`.
  - Loads, saves, and switches Wi-Fi credentials against Vibe Mode's shared `sysmeta` partition first (`wifi_ssid` / `wifi_password`), guaranteeing seamless Wi-Fi sharing across Vibe Mode and IDEAs.
  - Added allowlisted foreign-IDEA namespace reclamation (`board_store_reclaim_nvs_if_starved()` when `free_entries < 256`) on the default `nvs` partition while strictly preserving `sysmeta` and active system/XiaoZhi/Wi-Fi/BLE/product namespaces.
- **Direct product Wi-Fi Settings APIs (`mosaico_board_product.h`, `board_network.c`, `board_vibe_shared.c`)**:
  - Added `mosaico_board_network_is_remembered()`, `mosaico_board_network_change_snapshot()`, `mosaico_board_network_forget()`, and `board_store_clear_shared_wifi()` (clears Wi-Fi keys in `sysmeta` without touching custom shared keys or `vibe_prefs`), enabling products to implement Vibe Mode's 2-screen direct Wi-Fi flow natively with `MOSAICO_WITH_WIFI_SETUP_UI OFF`.
- **Regression tests**: Expanded `sim/test_network_owner.c` to 29 behavioral tests (remembered lookup, atomic status snapshots, forget, full-NVS RAM fallback, PMK cache invalidation) and extended `sim/test_board_store.c` for `board_store_clear_shared_wifi()`.

## 0.9.2 — 2026-12-24

Session AP lifecycle hardening, real-time audio lock hygiene, and BLE GATT CCCD headroom verified on ESP32-S31 hardware:

- **Session AP reopen & cross-mode transition safety (`board_session_ap.c`, `board_network.c`, `board_network_internal.h`)**:
  - Guarded rapid close→reopen transitions across the `CLOSING` state so reopening a private Session AP within ~150 ms after `Done` never leaks or fails against stale netif/AP teardown.
  - Hardened cross-mode Wi-Fi STA ↔ SoftAP Session AP handoffs (preserving flash credentials and clean station restoration).
  - Expanded `sim/test_network_owner.c` with Session AP reopen-race and cross-mode regression coverage (plus `sim/network_host/esp_random.h`).
- **Low-latency audio synthesizer locking (`mosaico_audio.h`, `mosaico_audio.c`, `sim/test_audio.c`)**:
  - Replaced blocking audio mutex waits on the UI/control path with a bounded 5 ms trylock and lock-free atomic state getters so active audio playback/recording never stalls frame rendering or touch input.
- **NimBLE multi-CCCD policy (`tools/verify_sdkconfig.py`)**:
  - Allowed `CONFIG_BT_NIMBLE_MAX_CCCDS` in `2..8` (`3..8` with HOGP) so product BLE 5.0 GATT services with multiple notify/indicate characteristics pass the strict sdkconfig gate.

## 0.9.1 — 2026-12-24

Wi-Fi provisioning reliability and setup UI polish verified on ESP32-S31 hardware:

- **Owner-serialized Wi-Fi scanning & offline reconnect drain (`board_network.c`, `board_prov_scan.c`)**:
  Moved `mosaico_board_network_scan_request()` onto the `BOARD_NETWORK_EVENTS` owner loop with coalescing instead of calling `esp_wifi_scan_start()` directly from the GSP render task. When the station is offline and blocked in an auto-reconnect loop (`ESP_ERR_WIFI_STATE`), the owner pauses background reconnect, drains the failing attempt via `esp_wifi_disconnect()` (never disconnecting an online station), retries until the scan finishes or times out, queues post-cleanup scans across `PROV_PHASE_CLEANUP`, and aborts in-flight scans before `station_change_request()`.
- **Atomic scan generation guard (`mosaico_board_network_scan_generation`, `mosaico_runtime_wifi_setup.c`)**:
  Added a lock-free monotonic scan generation counter so manual rescans (`↻`) and picker re-entry wait for a fresh scan completion (or timeout) instead of flashing stale cached rows that reorder underneath a tap.
- **SoftAP-to-STA flash persistence & transition resilience (`board_network.c`)**:
  Explicitly restored `WIFI_STORAGE_FLASH` in `apply_pending_credentials()` and handled `ESP_ERR_WIFI_NOT_STARTED` / `ESP_ERR_WIFI_STATE` across SoftAP→STA transitions without consuming connect attempts or tripping the provisioning watchdog.
- **Direct phone QR provisioning & R60-safe picker layout (`boot.json`, `mosaico_ui_gsp_boot.c`, `mosaico_runtime_panel.c`)**:
  Sized the Wi-Fi picker list to 3 full rows (`264 px`, eliminating row-4 slicing), added bilingual empty-list feedback (`暂无可用网络` / `No networks found`), added a direct R60-safe bottom `"用手机扫码配网"` / `"Set up on phone"` button that opens SoftAP QR even when no APs are scanned, regenerated `font_manifest.json`, and blocked Control Center pull-down while `boot_stage != 0`.
- **Regression tests**: Expanded `sim/test_network_owner.c` to 21 behavioral tests and extended `sim/gsp/runtime_setup.script` for direct phone QR entry and cleanup flows.

## 0.9.0 — 2026-12-18

Initial open-source release of **Mosaico IDEA SDK (`mosaico-idea-sdk`)** for
ESP32-S31 480×480 Mosaico IDEA products (ABI v3, scaffold revision 5,
compatibility `>=0.9.0`, ESP-IDF 6.2).

### System Runtime, BSP & Vibe Recovery
- Shared ESP-GSP 480×480 system runtime (`mosaico_core`, `mosaico_board`,
  `mosaico_iris`, `mosaico_voice`, `mosaico_wake`, `mosaico_task`, `esp_claw`,
  `esp_claw_runtime`) with floating XiaoZhi voice overlay, product modal
  handoff, real-time Wi-Fi lease, system countdown/reminders, and local
  automation rules.
- Bundled `esp-mosaico-bsp` 5-tree board support package (SPI2 QIO 80 MHz NAND
  / SPI3 CO5300 LCD, ES8311/ES7210 codec v2, BMI270/BQ27220/BMM150 sensors,
  `mosaico_nand_storage` + LittleFS `/nand` contract unified across
  `esp_claw_runtime` and product apps).
- Pinned `third_party/esp-mosaico-utils` submodule for retained Vibe Mode
  Recovery (`0.5.1` / `0.3.0` update contract), ESP-Iris Gateway, and
  `idf_ext.py` flash guards.
- Zero-patch driver guards (`cmake/mosaico_driver_guards.cmake`) and build-time
  compressed portal/asset embedding (`cmake/mosaico_web_assets.cmake`).

### Reusable Standalone C11 Components & Host Tooling
- `mosaico_gfx` (`1.2.0`): pure-float RGB565 anti-aliased 2D rasterizer
  (`-O3 -fno-math-errno`), 4-px CO5300-aligned dirty tracking, blend/transform
  blitters, `mosaico_theme.h` 480×480 design tokens, inertial scroll, hit boxes,
  and fontless 2D UI widgets.
- `mosaico_canvas_font` (`1.0.0`) & `mosaico_fonts` (`5.2.0`): reentrant
  multi-instance UTF-8 2D typography engine with baked A4/RLE-A4 faces,
  bilinear scaling, zero-copy `GFB1`/`GSPB` reader (`mosaico_gfb_reader.h`),
  PSRAM FreeType OTF LRU cache (`mosaico_otf_cache.h`), CJK kinsoku word-wrap,
  and vertical CJK layout.
- `mosaico_audio` (`1.0.0`) & `mosaico_dsp` (`1.0.0`): 16 kHz pure-float
  6-voice synth, 13 UI SFX, drone/Morse/ambient noise, Q16.16 resampling stream
  ring, thread-safe 8-slot voice recorder, and real-time 256-pt FFT / A-weighted
  dB(A) / 512-sample YIN pitch detector.
- `mosaico_jpeg` (`1.1.0`) & `mosaico_zlib` (`1.1.0`): zero-allocation
  Baseline JFIF RGB565 JPEG encoder + cross-platform SOF0 decoder (ESP32-S31
  ROM `tjpgd` / pure-C11 host decoder), PSRAM-first aligned allocators, and
  zero-internal-SRAM zlib inflate.
- `mosaico_tz` (`1.0.0`), `mosaico_calendar` (`1.0.0`), `mosaico_qr` (`1.0.0`),
  `mosaico_pixel` (`2.0.0`), and `mosaico_json.h`: IANA timezone & POSIX DST
  catalog, offline 1901–2099 Chinese lunar calendar & 24 solar terms, ISO/IEC
  18004 QR + QOI encoder, Bayer RGB565 pixel primitives, and zero-alloc JSON
  helpers.
- Reusable host CMake package (`cmake/mosaico_host_components.cmake` exposing
  `mosaico::*` / `mosaico::sdk_host`), runnable end-to-end integration demo
  (`examples/canvas_app_demo/`), [Reusable SDK Components](docs/REUSABLE-COMPONENTS.md)
  guide, product scaffold (`examples/product_template/`), and Node 24 GitHub
  Actions CI.
