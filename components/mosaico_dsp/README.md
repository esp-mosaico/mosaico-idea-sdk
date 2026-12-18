# mosaico_dsp

Single-precision, zero-allocation 16 kHz real-time audio DSP engine for
ESP-Mosaico products (tuner, dB meter, spectrum visualizer, clap trigger,
audio-reactive scenes).

## Capabilities

- **Thread-safe 512-sample PCM16 ring buffer** (`mosaico_dsp_feed()` from mic
  tap or audio task; `mosaico_dsp_analyze()` / `mosaico_dsp_analyze_ex()` from
  UI/render task with 0-us early exit when `sample_seq` is unchanged).
- **256-point Hann-windowed radix-2 FFT** (`bands32[32]`, `peaks32[32]`,
  `chroma12[12]`, `scope_wave[128]`).
- **A-weighted dB(A) SPL meter** (`db_fast`, `db_slow`, `db_max`, `db_avg`,
  `rms_dbfs`, `mosaico_dsp_reset_stats()`).
- **Spectral-flux transient/clap detector** (`onset_flux`, `clap_edge`).
- **Optional 512-sample YIN pitch detector** (54 Hz A1 .. 1142 Hz D6, parabolic
  interpolation within ±1 cent, configurable A4 reference 415–446 Hz,
  `mosaico_dsp_midi_name()`, `mosaico_dsp_midi_to_hz()`).
- All working scratch buffers live inside `mosaico_dsp_t` (allocate in PSRAM on
  ESP32-S31 to keep internal SRAM and render-task stack usage near zero).
