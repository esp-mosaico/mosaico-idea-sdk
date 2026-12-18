# mosaico_zlib

Cross-platform PSRAM-first memory allocation helpers and zero-internal-SRAM
`zlib` inflate for compressed Mosaico product assets (`ZLIB_HDR`, icons, 3D
meshes, web bundles, lookup tables).

## Highlights

- **Zero internal SRAM scratch**: on ESP32-S31 (`ESP_PLATFORM`), allocates the
  ~11 KiB `tinfl_decompressor` state in PSRAM via `mosaico_psram_malloc()`,
  inflates via Silicon ROM `miniz` (`tinfl_decompress`), verifies both the
  stream and output Adler-32 checksums when `expected_adler != 0`, and frees
  the decompressor immediately.
- **Identical host behavior**: delegates to system `zlib` (`uncompress` +
  `adler32`) on macOS and Linux.
- **PSRAM-first allocation helpers**: `mosaico_psram_malloc()`,
  `mosaico_psram_calloc()`, `mosaico_psram_realloc()`, `mosaico_psram_free()`
  prefer `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT` on firmware with automatic
  fallback to `MALLOC_CAP_8BIT`.
