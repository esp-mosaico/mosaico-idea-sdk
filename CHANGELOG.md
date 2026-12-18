# Changelog

## Unreleased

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
