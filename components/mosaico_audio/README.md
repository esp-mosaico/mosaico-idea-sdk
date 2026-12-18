# mosaico_audio

16 kHz mono audio synthesizer, procedural ambient noise engine, PSRAM streaming
PCM resampler, immutable PCM clip player, and reentrant multi-slot voice
recorder/pitch-shifted player (pure `float`/integer, zero `double`).

Outputs 320-sample (20 ms) mono PCM16 frames aligned directly with
`mosaico_board_product_audio_stream_write()`.

## Layers & Capabilities

- **6-voice polyphonic synthesizer** (`mosaico_audio_note()`, `mosaico_audio_sfx()`):
  sine, triangle, square, organ, strings, Karplus-Strong plucked string,
  inharmonic singing bowl, and impulse click, plus 13 built-in UI/tool SFX
  presets.
- **Continuous generators**: 4-string harmonic drone (tanpura/organ/strings/sine)
  with string pluck boost, singing bowl rub resonance, and clickless 700 Hz
  Morse sidetone.
- **Dual-layer procedural ambient noise** (`mosaico_audio_set_noise()`): white,
  Paul Kellet 7-pole pink, brown, rain drops, and ocean LFO surf with master
  sleep fade.
- **On-demand PSRAM streaming resampler** (`mosaico_audio_stream_*()`): 0 B RAM
  while closed; accepts 4 kHz–96 kHz mono/stereo PCM16, downmixes + Q16.16
  linearly resamples to 16 kHz, enforces prebuffer + clickless fade envelope,
  and reports live VU level.
- **Reentrant 8-slot voice recorder** (`mosaico_audio_rec_*()`): lock-free
  atomic fast-path for high-priority mic taps, per-instance 120 Hz HPF + soft
  noise gate, PSRAM lazy slot allocation, normal / 1.35× / 0.78× pitch playback,
  and lock-protected query & waveform level helpers.
