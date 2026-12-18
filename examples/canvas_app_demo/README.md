# Canvas App Integration Demo (`examples/canvas_app_demo`)

Standalone host demo showing how to consume the reusable `mosaico-idea-sdk`
C11 components in one line via `cmake/mosaico_host_components.cmake`:

- `mosaico::gfx` + `mosaico_theme.h` + `mosaico::pixel`: 480×480 RGB565 anti-aliased canvas, official OLED tokens, 4-px dirty rect tracking, Bayer dithering, and UI widgets
- `mosaico::canvas_font` + `mosaico::fonts`: multi-instance UTF-8 typography with FreeType OTF CJK fallback and word-wrapping
- `mosaico::qr`: ISO/IEC 18004 QR code rendering onto RGB565
- `mosaico::audio` + `mosaico::dsp`: 16 kHz pure-float synthesis fed into 256-pt FFT + YIN pitch detection (440 Hz A4 verification)
- `mosaico::tz` + `mosaico::calendar`: POSIX timezone lookup and offline Chinese lunar calendar / solar terms
- `mosaico::zlib` + `mosaico::jpeg` + `mosaico::json`: PSRAM-first aligned allocation, zlib inflate with Adler-32 verification, zero-alloc JSON helpers, and 480×480 RGB565 Baseline JPEG encode/decode round-trip

## Build and run

```sh
cmake -S examples/canvas_app_demo -B build-canvas-demo
cmake --build build-canvas-demo
ctest --test-dir build-canvas-demo --output-on-failure

# Optional: write the rendered 480x480 dashboard JPEG for visual inspection
./build-canvas-demo/mosaico_canvas_app_demo --out-jpg build-canvas-demo/preview.jpg
```

To point at an external SDK checkout:

```sh
cmake -S examples/canvas_app_demo -B build-canvas-demo \
  -DMOSAICO_IDEA_SDK_ROOT=/absolute/path/to/mosaico-idea-sdk
```
