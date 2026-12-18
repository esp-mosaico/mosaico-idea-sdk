# Mosaico IDEA SDK architecture

This document describes the structure of the Mosaico IDEA SDK baseline
**as it is built today** on ESP32-S31 Mosaico with a 480×480 square panel.
Where a translation unit is larger than its responsibility warrants, that is
stated plainly rather than described as already split.

## Dependency rules

```text
main (product)
  -> mosaico_board (hardware-family integration)
      -> mosaico_core (interaction controller)
          -> UI seam, implemented in src/gsp/, and the UI cues
              -> ESP-GSP (the precompiled system scene in ui/)
          -> mosaico_fonts (the conversation font's catalog)
          -> mosaico_qr (runtime QR images)
      -> mosaico_wake (ESP-SR single-mic MR AFE + WakeNet9)
      -> mosaico_voice (pinned esp_xiaozhi + Opus)
      -> mosaico_iris (ESP-Iris Gateway + Recovery hand-over)
      -> mosaico_task (internal queue/TCB, PSRAM reaper stack)
      -> bundled read-only esp-mosaico BSP
```

Dependencies point downward only. The UI seam's implementation never calls
`mosaico_rt_*` or `mosaico_hw_*`; it receives values from the runtime
controller and reports back through `runtime_ui_event()`. Background tasks
never call runtime or GSP APIs directly and post copied events to the board
queue instead.

`mosaico_product_descriptor_t` is the additive product ABI. It wraps the legacy
content adapter with lifecycle, copied events, coordinate input, voice policy
and a bounded frame cadence. The descriptor is copied at initialization; its
adapter, ops and context targets remain product-owned lifetime objects.

`mosaico_iris` is an integration layer below the board startup boundary, not
a product extension point. It publishes Gateway-visible status and application
health, and coordinates the hand-over from `ota_0` to the esp-mosaico-utils
Recovery in `vibe_mode` (`app/test`), which writes every update
(`recovery-first-workflow.md`). It starts after the state required for a
truthful status snapshot exists, and adds no callbacks, fields or version
changes to the public product adapter ABI.

The existing `mosaico_hw_*` hooks are retained for API compatibility:
`mosaico_board` names one symbol of each hook unit on the link line (`-u`),
because ESP-GSP's ESP-IDF adapter sources are compiled into its archive and the
application both, so the archive cannot be linked whole. A future ops-table API
may replace that link-time inversion, but it must be introduced additively.

The active board support package is the minimal read-only source bundle of
github.com/esp-mosaico/esp-mosaico-bsp under `third_party/esp-mosaico`, imported
by path in `cmake/mosaico_baseline.cmake`: `esp-mosaico-bsp` (including
`bsp/mosaico_boot_handoff.h`), `espressif__spi_nand_flash` (`1.4.4`),
`espressif__dhara` (`1.1.0`), optional `mosaico_nand_storage`
(`CONFIG_MOSAICO_NAND_STORAGE_ENABLE=y`), and `joltwallet__littlefs` (`1.23.0`).
Its `SOURCE.json` records the reviewed commit,
all five Git trees, the reviewed local patch and every redistributed blob;
configure and release gates verify that inventory. The CO5300 panel,
CST9220-family touch, official BMI270/BMM150 sensors, BQ27220 (`0.2.0`), and
`esp_codec_dev` (`~2.0.0-beta5`) drivers are registry components in the
dependency locks. A separate BSP checkout is available only through the
explicit non-release development override.

When the Recovery's bootloader has left its splash on the panel, it publishes a
one-shot marker in LP STORE15; `bsp_display_new()` consumes it and adopts the
awake panel without a reset, Sleep Out or Display On, keeping the bootloader's
brightness until the board applies its own. Without the marker it resets and
fully initializes the panel.

## The UI

ESP-GSP draws the UI: the runtime runs on a precompiled system scene, behind
the UI seam below.
ABI v3 composes one to six product fragments into the system scene and exposes
product-only typed binding helpers. A supplied product descriptor is validated and copied,
its state is restored before UI startup, and its callbacks start on the first
render tick; only a NULL descriptor selects the placeholder product. How the system UI is built on GSP is in
`GSP-UI-ARCHITECTURE.md`; build and gates are in `DEVELOPMENT.md`, "The GSP
UI". Neither the framework nor the bundled BSP (built with
`CONFIG_BSP_DISPLAY_LVGL_ENABLE=n`) depends on LVGL.

## Component conventions

Each reusable component follows the same layout:

- `include/`: stable headers visible to consumers.
- `private/`: contracts shared only by translation units in the component.
- `src/`: implementation.
- `*_sources.cmake`: canonical source list shared by all build targets.

Adding a core source means updating only `mosaico_core_sources.cmake`; both
ESP-IDF and the simulator consume it. The fonts component follows the same
rule via `mosaico_font_sources.cmake`.

## Current file map

### `mosaico_core`

- `src/mosaico_runtime.c` orchestrates lifecycle, tick and navigation through
  private owner operations. `mosaico_runtime_product.c` owns the descriptor,
  product context/callback lifetime, modal state and frame scheduling;
  `mosaico_runtime_keys.c` owns pressed/held keys, cancellation and click timing;
  `mosaico_runtime_voice.c` owns microphone consent/capture, status/transcript,
  activation state and what the voice card shows. Those states are
  file-private; callers use operations rather than writable state accessors.
- `mosaico_runtime_gesture.c` owns gesture classification, coordinates, edge
  residuals and cancellation admission. Other owners keep their own lifetimes:
  runtime tick/persistence/display power in `mosaico_runtime.c`, haptic/hint
  state in chrome, preview/commit state in content motion, settle/reset state
  in panel. `mosaico_runtime_setup.c` routes explicit setup requests to the
  registered pages. Optional Wi-Fi and help components own navigation within
  those pages.
- `mosaico_runtime_state_t R` (linked as `mosaico_private_runtime_state`) still coordinates screen/navigation, the
  deadlines that decide behaviour, theme and language through
  `private/mosaico_runtime_internal.h`. It is not a private state accessor for
  the owners above, and it holds no drawing.
- The runtime owners draw nothing: every surface draws behind the UI seam,
  `private/mosaico_ui.h` (plain C), and reports back through
  `runtime_ui_event()`. `src/gsp/` implements it on ESP-GSP over the scene in
  `ui/`: `mosaico_ui_gsp_root.c` fans the seam's build, tick, theme and
  language out to the surfaces, and each `mosaico_ui_gsp_<surface>.c` drives
  its fragment through the generated typed helpers. Some seam calls are
  no-ops on GSP (the stage's follow, rebound and snapshot calls, for
  example): GSP runs that motion itself.
- `src/mosaico_product.c`, `src/mosaico_product_contract.c`,
  `src/mosaico_content_adapter.c`: the versioned product ABI, its validation,
  and the legacy content-adapter shim.
- `src/ui/mosaico_ui_cues.c` (+ `mosaico_ui_cue_assets.inc`): the stateless,
  offset-addressable system cue vocabulary shared by firmware and simulator.
- `src/port/mosaico_opa.c` and `src/port/mosaico_text_layout.c`: the LVGL UI's
  opacity rules and label layout in plain C (derived from LVGL 9.5; frozen
  vectors hold them). The firmware compiles `mosaico_opa` (its opacity rail);
  `mosaico_text_layout` is built only by its host test.
- `include/mosaico_spec.h` mirrors the checked-in UI interaction spec
  (`v3.0.0-mosaico-480`). Never re-derive its numbers in product code.

The seam's surfaces are stateless with respect to the controller: they accept
all state as parameters and emit intent through `runtime_ui_event()`. Do not
split setup/panel/touch state merely to reduce line count.

### `mosaico_board`

- `src/board_start.c` owns the build-profile guards and the start-up: the
  configuration check, the service order, the keys and the cleanup of a failed
  start. It calls the UI's display and runtime steps (`private/board_start.h`)
  in `board_start_gsp.c`. `board_events.c` owns the cross-task event queues,
  key resynchronization and the drain that the pump runs on the UI's task: the
  hooks around the runtime's tick on GSP's render task (`board_pump_gsp.c`).
  Startup failure stops background producers before the display and deletes
  queues last.
- The files that meet GSP carry its name (`_gsp`): `board_display_gsp.c`
  describes the panel to GSP's presenter; `board_metrics_gsp.c` owns the
  dropped events and the memory report; `board_perf_gsp.c` runs the gesture
  suite (its cases in `private/board_perf_swipe.h`).
  `board_product_validate.c` is the pure portal-configuration validator the
  simulator compiles too.
- `board_supply.c` raises the S31's 1.1 V regulator before `app_main` when the
  Recovery's bootloader left it low (ESP-IDF runs the PVT auto dbias), and
  makes every restart hand the regulator back to the PMU and reset the
  digital system.
- Hardware-family services each own a `board_*.c` module with init, failure
  cleanup, deinit and a private contract in `private/`: `board_audio.c`
  (ES8311 codec owner), `board_voice*.c` and `board_voice_conversation.c` (the
  single turn arbiter), `board_network.c` with `board_prov_*` (Wi-Fi,
  provisioning portal, captive DNS), `board_store.c` (product-isolated NVS),
  `board_clock.c`, `board_imu.c`, `board_indicator.c`, `board_power.c`,
  `board_mdns.c`, `board_product_audio.c`, `board_subboard.c` (expansion
  boards), `board_ui_cue.c`.
- `src/mosaico_hw_hooks.c` implements every `mosaico_hw_*` hook: the thin surface
  the runtime calls, kept on the link line with `-u`.

### Other components

- `mosaico_wake`: the detection layer. Every cross-task input is an atomic
  mailbox consumed only by the fetch task. `mosaico_wake.c` owns the AFE
  lifecycle, the feed, the fetch task and the turns; `_followup.c` the
  passive follow-up wait; `_barge.c` the experimental speech barge-in,
  compiled only when enabled; `_disabled.c` the stubs without the wake
  word. `private/mosaico_wake_internal.h` holds the context they share.
- `mosaico_voice`: the owner task owns session orchestration and the media
  read cursor: `mosaico_voice.c` (the task, lifecycle and public API) with
  `_session.c`, `_realtime_session.c`, `_tts_flow.c` and `_protocol.c`,
  sharing the context in `private/mosaico_voice_owner.h`. Private owners
  hold the rest behind opaque contexts, and their mutable state is not
  shared with the coordinator:
  - `_downlink.c`: receive pool/queues, feeder, jitter buffer, decode/playback
    and error mailbox; it reads atomic generation fences.
  - `_provision.c`: activation HTTP/NVS identity, the binding snapshot and the
    transport configuration cache.
  - `_pcm.c`: the capture ring, writer mutex and monotonic cursor.
  - `_tts.c`: ordered START/STOP identity, its wire mutex and generation.
  - `_turn.c`: the producer queue, ARM/STOP fences and slot claims, whose
    identities survive PCM cursor wrap and queue-index reuse.
  - `_uplink.c`: the transmit frame, absolute media clock and loss accounting.
  - `_realtime.c`: callback leases, media guards, transcript authorization and
    request mailboxes, changed in one turn-lock transaction.
  - `_transport.c`: the SDK handle, event registration and the MCP engine the
    SDK borrows; a deinit timeout retains both until the SDK releases its tasks.
  - `_events.c`: transport/audio/goodbye mailboxes paired with their serials;
    an unseen disconnect survives a later CONNECTED.
  - `_response.c`: reply/STT/MCP deadlines, TTS observations, abort barriers
    and drain timing; overdue work waits until the coordinator can claim its
    session boundary.

  TTS callbacks and session-close transactions take the wire mutex before the
  turn lock; uplink operations run only in the session task. Shutdown closes
  producer admission, drains callbacks and stops downlink before destroying
  resources. Downlink and TTS release their borrowed closing fence before
  realtime is destroyed, and PCM is released after it; TTS releases its
  borrowed transport epoch before the event owner is destroyed. Mailbox locks cover
  data only; SDK calls, board callbacks and cross-owner transactions stay in
  the coordinator outside them.
- `mosaico_iris`: the Gateway status/control and Recovery hand-over glue,
  including the screen capture (`mosaico_iris_screen_gsp.c` mirrors GSP's
  presented frames). Routine logs, restart, screen, updates and crash evidence
  flow through ESP-Iris; raw serial is not a parallel product debug transport
  while Gateway owns USB.
- `mosaico_task`: the process-lifetime reaper with an internal queue/TCB and
  a PSRAM stack, plus the `vTaskDeleteWithCaps()` self-deletion redirect.
- `mosaico_fonts`: the glyph store (bitmap fonts and icon masks) with its
  deterministic manifest tooling, the GSP proxy fonts and icon font, and the
  reader of the conversation font's catalog in `font`
  (`components/mosaico_fonts/FONT-SOURCE.md`).
- `mosaico_qr`: a QR module map and its pixels in plain C (derived from LVGL
  9.5's `lv_qrcode`), and a lossless QOI encoder, for the runtime QR images.
- `mosaico_jpeg`: baseline JFIF RGB565 JPEG codec (zero-allocation 4:2:0
  encoder plus cross-platform SOF0 decoder using Silicon ROM `tjpgd` on
  ESP32-S31 and zero-dependency C11 on host).
- `mosaico_zlib`: PSRAM-first heap helpers and zero-internal-SRAM `zlib`
  inflate (Silicon ROM `miniz` on ESP32-S31, standard `zlib` on host).
- `mosaico_tz`: global 42-city / 88-alias timezone catalog, POSIX TZ / DST
  helpers, zero-allocation IP-geo JSON parser, and PSRAM-backed async HTTPS
  auto-timezone / coarse-location worker.
- `mosaico_calendar`: offline 1901–2099 Chinese lunar calendar, 24 solar terms,
  stem-branch/zodiac formatting, festivals, and exact Gregorian JDN math.
- `mosaico_dsp`: single-precision 16 kHz real-time FFT, A-weighted dB(A),
  32-band spectrum, 12-pitch chroma, clap onset, and YIN pitch detection.
- `mosaico_gfx`: single-precision/integer RGB565 anti-aliased 2D canvas
  rasterizer with official 480×480 design tokens (`mosaico_theme.h`), LUT trig
  helpers, 4-px CO5300-aligned dirty tracking, inertial scroll & fontless 2D
  widgets, RGB565 blend/scale/affine-xform/strip/mirror blitting,
  A4/RLE-A4/packed-A4 glyph blitting, and bilinear A8 scaling.
- `mosaico_canvas_font`: reentrant UTF-8 2D canvas font renderer and typography
  layout engine (baked A4/RLE-A4 faces, bilinear glyph scaling, automatic
  system GFB1/OTF fallback, ellipsization, O(N) word wrap with CJK kinsoku
  rules, and vertical CJK columns).
- `mosaico_audio`: 16 kHz pure-float 6-voice synthesizer, UI SFX presets,
  dual-layer ambient noise engine, PSRAM Q16.16 resampling stream ring buffer,
  PCM clip player, and reentrant multi-slot voice recorder.

## Threading

The runtime runs on GSP's render task: a 10 ms GSP timer ticks it, GSP's
pointer observer hands it each touch sample, GSP's event callback hands it the
scene's `call` actions, and the product's callbacks run there too. The board's
pump runs around the tick on the same task (`board_pump_gsp.c`): it drains the
key, voice, provisioning and product event queues before the tick and runs the
board's own renderers (indicator, haptics) after it. A task that must act on
the runtime hands the call to the render task (`board_ui_stop_product()`); GSP
has no UI lock, so the render task is the runtime's only owner. Audio, IMU,
storage, and networking run outside it. Their cross-thread contracts are
queues or atomic latest-value mailboxes; callbacks must not retain borrowed
stack data. The pump must never block.

All runtime timestamps use the seam's clock, `mosaico_ui_clock_ms()` (the
FreeRTOS tick in milliseconds), including the timestamps of board product
events. The pump samples one `now` per pass and passes it to the entry points;
runtime code that runs later in the same pass (GSP's scene calls and input,
product callbacks, board hooks) reads the clock through `runtime_now()`, which
routes it through the same monotonic guard, so no stamp runs ahead of the
`now` the next tick sees. Absolute deadlines go through the wrap-safe helpers
in `mosaico_time.h`, and elapsed durations use `mosaico_elapsed_ms()`, which
reads a stamp from later in the pass as zero rather than as a wrapped 49.7
days. Mixing clocks or comparing raw absolute ticks breaks key arbitration,
suspension windows, and animation settlement after tick wrap.

## Physical key semantics

Two keys reach the board, and both post raw edges only — all disambiguation
lives in the runtime. The power key is handled by the hardware power path.

- Lock key (AI-BUTTON, `GPIO7`): single click walks the back chain
  (active setup → panel → product modal → voice → style → mode); a
  click closes the control centre with its detail pages; on the home screen it
  blanks the display, and when blanked it wakes it. Double click returns home.
  A 550 ms hold opens a hands-free voice turn and keeps listening after
  release; a further single click interrupts it.
- Action key (BOOT, `GPIO61`): no system semantics. Its raw edges are passed
  through to the product.

There is no two-key chord, no `on_key_double` product hook, and `CHORD_PTT`
is retired.

## Charging screen and Wi-Fi keyboard

The power snapshot publishes the charge trend separately from the external
power keep-awake input. Only the power owner advances the trend filter, every
8 seconds. While charging, screen-off displays the charging surface for
8 seconds before Display Off; unplugging returns to the normal off fade.
The off overlay remains above every product and system surface.

The Wi-Fi page opens the on-device scan and password flow. A configured
network also offers password replacement. Password text is bounded, read only
at submit and cleared on submit, Back, Close or page changes. The network owner
holds replacement credentials in RAM until DHCP succeeds, then commits them;
failure or a 20-second timeout restores the previous configuration. A reboot
during the attempt therefore preserves the working network. Credentials never
enter logs. The phone/QR route remains available from the keyboard.

The simulator exposes `wifi_submit`, `wifi_ssid` and `charging` commands for
these surfaces. Actual Wi-Fi storage, radio transitions, charging hardware and
panel blanking still require device acceptance; see
[Device workflow](recovery-first-workflow.md).

## Voice conversation ownership

`mosaico_voice` is the sole XiaoZhi audio-session owner. `board_voice` keeps
the hands-free conversation policy across capture, processing, speaking and
follow-up, and is the only module that calls both the `mosaico_wake_*` and
`mosaico_voice_*` control APIs. A wake origin opens one `REALTIME` generation
with a 60 ms Opus cadence; a physical PTT origin is a bounded `MANUAL` upload.
During a reply the uplink carries zero PCM, arbitrary speech over TTS is not
admitted in the release profile, and only the local quiet-then-speech gate
reopens same-lease PCM after the reply drains. The protocol, thresholds, the
lock-key turn, loss policy and hardware acceptance are in `VOICE-XIAOZHI.md`.

## Display transport

GSP's presenter owns the display path (`board_display_gsp.c` describes the
panel to it): GSP renders into an internal partition buffer and composes the
frame into one of two TE compose buffers in PSRAM, so the next frame is
composed while the current one is still going out, and the push waits for the
panel's TE edge (`GPIO43`, `CONFIG_BSP_CO5300_ENABLE_TE=y`). The CO5300 takes
RGB565 high byte first, which the presenter swaps as it pushes, and misdecodes
a write window that starts or spans an odd number of pixels, so GSP aligns its
raster areas to a 2x2 grid. A full frame does not fit inside one panel period;
See [hardware performance measurement](PERFORMANCE-BASELINE.md).
The board keeps the panel and panel-IO handles for the process lifetime,
because the BSP exposes no touch teardown that also owns the I²C panel-IO
handle.

The IMU polling task and its BSP sensor are also process-lifetime resources.
Board startup is one-shot; failed initialization stops and releases the sensor,
while successful initialization keeps the worker until device restart.

Screen-off does not use `bsp_display_off()`: the display must keep running so
that the key, voice and power queues that light the screen again keep being
drained. Instead the runtime fades a black overlay for 150 ms and the board
then clears AMOLED emission with `esp_lcd_panel_disp_on_off()`. There is no
backlight pin; brightness is CO5300 register `0x51` via
`bsp_display_brightness_set()`.

The framework builds the BSP with `CONFIG_BSP_DISPLAY_LVGL_ENABLE=n`, so the
BSP has no LVGL display path (`bsp_display_start*()`, `bsp_display_lock()`) and
pulls neither `esp_lvgl_adapter` nor LVGL.

## Memory ownership

Large persistent buffers must name their allocation class explicitly:

- PCM history, rendered recurring cue caches, the 24 KiB cue worker stack, and
  the 32 KiB XiaoZhi owner stack: PSRAM;
- the 8 KiB microphone capture stack: internal SRAM, because the S31 runs the
  VoIP AEC inline on that task and lifetime telemetry exceeds a 4 KiB budget;
- GSP's two TE compose buffers (full 480×480 RGB565 frames): PSRAM; its
  partition buffer (16 rows): internal SRAM;
- GSP's render and decode task stacks: PSRAM. Product callbacks run on the
  render task and can persist NVS or mmap assets, and ESP-IDF asserts that the
  running task's stack is internal DRAM while the external-memory cache is
  frozen, so flash and mmap calls from PSRAM-stack tasks go through
  `esp_flash_dispatcher`, which the board initializes before the UI starts;
- the system scene bundle: embedded in the application image; the
  conversation font's catalog: mapped from the `font` partition, never copied;
- task-only Opus/PCM frame buffers: explicit PSRAM allocations, including
  objects below the generic malloc threshold;
- the 3 KiB capability-task reaper stack: PSRAM allocated during initialization,
  with its static queue and TCB retained in internal SRAM; allocation or task
  creation failure is reported before the reaper publishes readiness;
- the 6 KiB factory-reset stack: statically reserved internal SRAM, so explicit
  NVS erase does not depend on a late dynamic allocation;
- SPI DMA descriptors and ISR/Flash-sensitive task requirements: internal
  SRAM; no display buffer is allocated opportunistically during a flush;
- no silent fallback from a large PSRAM allocation to generic `malloc`.

External BSS/noinit remain disabled on the pinned S31 IDF; the reasons and the
qualification an enabling change needs are in
[SRAM optimization](SRAM-OPTIMIZATION.md). PSRAM users request heap
capabilities explicitly. The board and final configuration checks reject
unqualified placement options, and the build emits a static
`memory-report.json`.

Dynamic text and other live content are runtime text and images in the scene.
GSP's page flow and drawer keep their own transition snapshots.

A refactor must not add a task, queue, timer, an additional display buffer, or
per-screen cache without measurements.

## Extension points

New products provide an ABI v3 descriptor, GSP fragments, content adapter, model and
product-specific services. Background product tasks publish latest-value
snapshots and call `mosaico_board_post_product_event()` or the coalesced
`mosaico_board_product_invalidate()`; callbacks are delivered on the
runtime's task (GSP's render task). New hardware-family services belong in a dedicated
`mosaico_board/src/board_*.c` module with init, failure cleanup, deinit and a
private contract in `board_internal.h`.

A new system UI feature is a scene fragment (`mosaico_core/ui/fragments/`) and
a seam surface in `mosaico_core/src/gsp/` that accepts all state as parameters
and emits intent through `runtime_ui_event()`. State transitions and hardware
actions remain in the runtime controller.

Product state uses the board's product-id-isolated NVS envelope. Network/time,
motion and audio-meter snapshots are board services; finance, weather,
animation solvers and product audio policy remain in the consuming project.
See `PRODUCT-FRAMEWORK.md` for the full boundary.
