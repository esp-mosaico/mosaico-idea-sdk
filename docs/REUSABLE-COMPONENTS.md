# Reusable SDK Components

Beyond the ESP-GSP system shell, voice/wake services, and board runtime,
`mosaico-idea-sdk` provides standalone, host-testable C11 components designed
for custom 480×480 canvas apps, audio/DSP instruments, media pipelines, and
offline utilities. Every component compiles with zero warnings on both
ESP32-S31 (`ESP-IDF 6.2`) and native macOS/Linux hosts (Clang/GCC C11).

## Component catalog

| Component | Ver | Public header(s) | Host CMake target | Key capabilities & memory policy |
| --- | --- | --- | --- | --- |
| `mosaico_gfx` | `1.2.0` | `mosaico_gfx.h`, `mosaico_theme.h`, `mosaico_alpha4.h` | `mosaico::gfx` | Pure-float RGB565 anti-aliased 2D rasterizer (`-O3 -fno-math-errno`), 256-entry LUT trig, 4-px CO5300-aligned dirty tracking, `OPAQUE`/`LIGHTEN`/`MULTIPLY` blitters, official 480×480 OLED palette/geometry tokens, inertial scroll, hit boxes, fontless widgets (`toggle`, `progress`, `trend`, `page_dots`, `home_indicator`) |
| `mosaico_canvas_font` | `1.0.0` | `mosaico_canvas_font.h` | `mosaico::canvas_font` | Multi-instance UTF-8 2D typography (`-O3 -fno-math-errno`): baked A4/RLE-A4 faces, bilinear glyph scaling, automatic `font` partition fallback (GFB1 + FreeType OTF PSRAM LRU), supplementary A8 tables, ellipsization, O(N) ASCII + CJK kinsoku word-wrap, vertical CJK columns, optional audit hooks |
| `mosaico_fonts` | `5.2.0` | `mosaico_gfb_reader.h`, `mosaico_otf_cache.h`, `mosaico_gsp_conversation_font.h` | `mosaico::fonts` | Zero-copy `GFB1`/`GSPB` glyph pack reader and PSRAM-backed FreeType OTF/TTF set-associative LRU glyph cache (`0 B` internal SRAM) |
| `mosaico_audio` | `1.0.0` | `mosaico_audio.h` | `mosaico::audio` | 16 kHz pure-float 6-voice polyphonic synth (`-O3 -fno-math-errno`), 13 UI SFX, tanpura/organ/strings drone, Morse sidetone, singing-bowl resonance, dual-layer ambient noise, static PCM clip player, Q16.16 resampling PSRAM stream ring (4–96 kHz), thread-safe 8-slot voice recorder with 120 Hz HPF + soft noise gate |
| `mosaico_dsp` | `1.0.0` | `mosaico_dsp.h` | `mosaico::dsp` | Real-time 16 kHz pure-float 256-pt radix-2 FFT, Hann window, A-weighted dB(A) Fast/Slow, 32-band spectrum, 12-pitch chroma, 512-sample YIN pitch detector (±1 cent), onset/clap flux |
| `mosaico_jpeg` | `1.1.0` | `mosaico_jpeg.h` | `mosaico::jpeg` | Zero-allocation Baseline JFIF YCbCr 4:2:0 RGB565 encoder (AAN 8×8 FDCT) + cross-platform Baseline SOF0 decoder (ESP32-S31 ROM `tjpgd` with 4 KiB PSRAM pool; zero-dependency pure-C11 decoder on macOS/Linux) |
| `mosaico_zlib` | `1.1.0` | `mosaico_zlib.h` | `mosaico::zlib` | Cross-platform PSRAM-first allocators (`malloc`/`calloc`/`realloc`/`aligned_alloc`/`free`) and zero-internal-SRAM zlib inflate with optional Adler-32 verification (PSRAM `tinfl_decompressor` over ROM `miniz` on ESP32-S31; standard `zlib` on host) |
| `mosaico_tz` | `1.0.0` | `mosaico_tz.h`, `mosaico_tz_net.h` | `mosaico::tz` | Built-in IANA city catalog, DST-aware POSIX TZ formatter/applier, pure-C multi-provider IP-geo JSON parser, and async lookup worker |
| `mosaico_calendar` | `1.0.0` | `mosaico_lunar.h` | `mosaico::calendar` | Offline 1901–2099 Chinese lunar calendar, 24 solar terms, stem-branch/zodiac, festivals, and exact Gregorian JDN math |
| `mosaico_qr` | `1.0.0` | `mosaico_qr.h` | `mosaico::qr` | ISO/IEC 18004 QR code renderer to I1 bitmaps, RGB565 buffers, and lossless 3-channel QOI images |
| `mosaico_pixel` | `2.0.0` | `mosaico_pixel.h` | `mosaico::pixel` | Header-only RGB565 pack/unpack/blend primitives with exact 4×4 Bayer ordered dithering invariants |
| `mosaico_core` (JSON) | `0.9.0` | `mosaico_json.h` | `mosaico::json` | Header-only, allocation-free JSON string escaping and flat key/value lookup (`mosaico_json_escape`, `mosaico_json_get_str/int/bool`) |
| `mosaico_nand_storage` | BSP | `mosaico_nand_storage.h` | ESP-IDF only | Shared `/nand` LittleFS mount over QIO 80 MHz SPI NAND with 128 KiB PSRAM cache and explicit post-commit reclaim (bundled via `esp-mosaico-bsp`) |

## Using in ESP-IDF firmware (`main/CMakeLists.txt` or `product.json`)

Add the required component names to `PRIV_REQUIRES` in `main/CMakeLists.txt`
(or `build.private_requires` in `product.json`):

```cmake
idf_component_register(
    ...
    PRIV_REQUIRES
        mosaico_board
        mosaico_gfx
        mosaico_canvas_font
        mosaico_audio
        mosaico_dsp
        mosaico_jpeg
        mosaico_zlib
        mosaico_tz
        mosaico_calendar
        mosaico_qr
        mosaico_pixel
        mosaico_nand_storage
)
```

For build-time compressed HTML portals and read-only binary assets, include
`cmake/mosaico_web_assets.cmake`:

```cmake
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_web_assets.cmake")
    mosaico_embed_compressed_assets(${COMPONENT_LIB}
        TARGET_NAME my_web_assets
        GZIP     "hw/portal.html:portal_html_gz"
        ZLIB_HDR "assets/payload.bin:payload_z"
    )
endif()
```

## Using in native host tests and simulators (`cmake/mosaico_host_components.cmake`)

Host unit tests and desktop simulators can link the exact same C sources in one
line without copying file lists:

```cmake
include("${MOSAICO_IDEA_SDK_ROOT}/cmake/mosaico_host_components.cmake")

add_executable(my_host_test test_main.c)
target_link_libraries(my_host_test PRIVATE
    mosaico::gfx
    mosaico::canvas_font
    mosaico::audio
    mosaico::jpeg
    mosaico::zlib
    mosaico::tz
    mosaico::calendar
    mosaico::dsp)
```

Or link the aggregate `mosaico::sdk_host` target (plus `mosaico::product_contract`
when testing ABI v3 product descriptors/manifests).

Host CMake options and exported variables:

- `MOSAICO_HOST_ENABLE_FREETYPE` (`ON` by default): automatically discovers
  system/Homebrew FreeType and enables `MOSAICO_OTF_CACHE_HAS_FREETYPE=1` on
  `mosaico::fonts` / `mosaico::canvas_font`.
- `MOSAICO_HOST_REQUIRE_FREETYPE` (`OFF` by default): fail configure if FreeType
  is missing.
- `MOSAICO_HOST_EXTRA_COMPILE_OPTIONS`: optional compile flags (for example
  `-fsanitize=address,undefined`) forwarded to all `mosaico_sdk_host_*` static
  libraries.
- `MOSAICO_HOST_SYSTEM_FONT_OTF`: path to the bundled subsetted CJK+Latin OTF
  (`components/mosaico_fonts/assets/mosaico_conversation_subset.otf`).

See [examples/canvas_app_demo](../examples/canvas_app_demo/README.md) for a
complete runnable 480×480 dashboard demo that combines all reusable components
and exports a verified Baseline JPEG.

## Memory and symbol conventions

- **PSRAM-first large structs and framebuffers**: allocate 480×480 RGB565
  framebuffers (`460,800 B`), `mosaico_audio_t`, `mosaico_dsp_t`, and JPEG
  buffers with `mosaico_psram_aligned_alloc(64, ...)` / `mosaico_psram_calloc()`
  so internal SRAM stays reserved for DMA, Wi-Fi, and real-time audio tasks.
- **Zero double-precision soft-float in hot paths**: `mosaico_gfx`,
  `mosaico_canvas_font`, `mosaico_audio`, `mosaico_dsp`, and `mosaico_jpeg` use
  pure `float` / fixed-point integer math and carry `-O3 -fno-math-errno`.
- **Rect type disambiguation**: `mosaico_touch.h` defines `mosaico_rect_t`
  (`x, y, w, h`), whereas `mosaico_gfx.h` uses `mosaico_gfx_rect_t`
  (`x0, y0, x1, y1`) and `mosaico_box_t` (`x, y, w, h`) so both headers can be
  included together without collision.
- **Dirty-rect alignment**: `mosaico_canvas_mark_dirty()` expands horizontal
  bounds to 4-pixel multiples for CO5300 QSPI DMA flush alignment.
