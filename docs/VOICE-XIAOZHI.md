# XiaoZhi voice integration

Mosaico IDEA SDK uses the `esp_xiaozhi` component from the exact esp-iot-solution commit
`ad93efba5bdae662a7cffaff1fc113b7fa7bf393`, carried with the framework's
changes (session-generation fences, the WithCaps task reaper) in
`vendor/espressif__esp_xiaozhi`; `vendor/README.md` lists them and how to
upgrade. Ordinary reconnects reuse the last valid transport configuration so
weak networks do not repeatedly write the XiaoZhi token to NVS.

## Device flow

The reference board registers 14 built-in tools on each new MCP engine when
local storage is ready. CameraBoard adds two and direct search adds one.
`CONFIG_MOSAICO_SYSTEM_SCHEDULER` supplies nine timer and reminder tools.
`CONFIG_MOSAICO_DEVICE_MCP` supplies `self.get_device_status` (battery
percentage or null, volume, mute and brightness), `self.audio_speaker.set_volume`
(integer 0–100, zero mutes) and `self.screen.set_brightness` (integer 10–100).
`CONFIG_MOSAICO_AUTOMATIONS` supplies `self.automation.add` and
`self.automation.manage`. The [local automation guide](AUTOMATION.md) covers
voice examples, event and action hooks, pages and byte budgets. The tool
count stays constant as the user adds rules.
Disable the corresponding group if a product already owns those names.

Device commands are copied into a single-slot mailbox. GSP applies changes
using the existing runtime settings and HUD. A busy slot rejects new work.
The worker waits up to one second and cancels a pending command on timeout.
If the command is already applying, the outcome is unknown. Read back status
before retrying. The reply reflects runtime settings. Hardware writes retain
the existing asynchronous retry behavior.

1. In the reference firmware, open Connection and choose Wi-Fi. Enter
   a password on the device or join the displayed setup hotspot from a phone.
2. Check that the device obtained an IPv4 address and saved the network.
   Closing setup returns to the product. The phone portal handles Wi-Fi only.
3. Open Connection and choose the AI service. When XiaoZhi requires activation,
   use the current six-digit code in the XiaoZhi account flow. Wait for a
   ready connection. To retry or resume after choosing Later, open the service
   again. Products can supply [their own presenters](SETUP-COMPONENTS.md).
4. Say `你好小智`, wait for the automatic listening view, then speak normally.
   ESP-SR VAD hands the initial capture to the continuous realtime stream after
   800 ms of confirmed silence; XiaoZhi server VAD owns later utterance
   boundaries. A physical key remains the deterministic MANUAL fallback: hold
   it while speaking and release it to end that discrete upload.

The single ES8311 codec is configured as 32-bit stereo. Each frame carries
the board's two 16-bit `MR` sub-channels: the analog microphone and the DAC
loopback that serves as the AEC reference. ESP-SR 2.4.6 uses `AFE_TYPE_FD`,
`AEC_MODE_FD_LOW_COST`, `AEC_NLP_LEVEL_AGGR`, WebRTC VAD and WakeNet9 before
publishing post-AEC 16 kHz mono PCM to XiaoZhi. This pairs the bounded-cost S31
AEC mode with an aggressive nonlinear residual-echo profile; it is not the
high-performance AEC mode, and the resulting signal is not assumed to separate
arbitrary double-talk safely. NS,
single-microphone array enhancement and post-AEC AGC are disabled. The S31
build has no internal AFE task — `feed()` runs AEC inline and `fetch()` pulls
the ring and runs VAD/WakeNet inline — which is why the AFE ring is sized at
50 chunks. This follows the topology used by the official client without
importing its GMF layer.

WakeNet admits a new automatic conversation while XiaoZhi is ready. An admitted
`你好小智` keyword also interrupts current TTS: it invalidates old playback,
aborts the old response and replaces the audio session while retaining realtime
listening for the new turn. Once a REALTIME lease is active, passive follow-up
ARM/START/STOP requests remain activity hints; they do not replace it. During
TTS, AEC continues to use the live loopback reference while the realtime media
gate preserves the 60 ms Opus cadence with zero PCM. The release profile does
not admit arbitrary speech over that reply: `CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE`
is off because pure-TTS residuals and real double-talk overlapped in enclosure
measurements. The local `你好小智` WakeNet phrase remains an explicit interruption
through live AEC, and a physical PTT action remains a deterministic MANUAL
replacement that can mute playback immediately. The calibrated arbitrary-speech
gate remains in source only for opt-in enclosure experiments; if enabled,
XiaoZhi server VAD still owns the admitted cloud utterance boundary. The core0
audio task applies ES8311 hardware mute no later than a 20 ms playback/capture
boundary. MANUAL release includes at most 20 ms of post-roll, with a 100 ms
wall-clock fallback if microphone capture stalls.
While waiting for a wake phrase with a silent speaker, WakeNet is armed and AEC
is bypassed. VAD keeps running so the WebRTC noise floor adapts, and the first
turn after a long idle endpoints as fast as any other; its state is ignored
until a turn is active. WakeNet is closed while a capture owner is active and
re-arms through AEC during a replaceable response. If a product ambient stream
owns the speaker, endpoint VAD remains bypassed but AEC stays active so the live
MR reference is not ignored. The stream only publishes an atomic reference
request; the AFE fetch owner performs every AEC/VAD transition. Normal endpoint
AEC and VAD are restored on that same owner before the first post-detection
frame, avoiding cross-task ESP-SR calls without moving its workspace into
scarce internal SRAM.
The long-lived XiaoZhi control transport stays connected. After each transport
connect the owner may open one bounded warm audio session
(`MOSAICO_VOICE_WARM_SESSION_SECONDS`, default 30 s, 0 disables) so the server
hello, UDP media channel and session key are already negotiated; an unused warm
session closes on expiry and never re-arms itself. A wake-originated generation
sends exactly one `listen/start` in `REALTIME` mode. Its initial local endpoint
does not send `STOP_LISTENING`: ownership transfers to the continuous encoder
pump, which preserves the Opus/media clock through processing and playback.
Each accepted TTS `START` binds a new media guard to that exact response. The
guard sends zero PCM throughout ordinary playback and its 400 ms drain; after
a normal response drain it enters `FOLLOWUP_GUARDED` on the same audio
generation. The pump remains zero-filled until the wake pipeline accepts its
exact follow-up token after both the configured quiet and speech evidence. That
token releases bounded retained PCM without a second listen/start; response
drain, quiet, pure TTS or environmental sound alone cannot reopen the stream.
Idle/hard timeout, explicit dismissal, terminal transport error or server
goodbye ends the lease. The owner deliberately does not send
`esp_xiaozhi_chat_send_wake_word()` because that independent server edge can
race the user's actual request.
If AFE initialization or feed fails, physical PTT remains usable through a
degraded direct microphone path.

### Diagnosing playback-volume-dependent wake failures

With board performance telemetry enabled, `voice_sample` reports WakeNet
admission (`ready=`), the lock-key gate (`manual=`), playback-reference
activity, detection/failure counts, raw MR
levels and the processed audio meter at the existing log interval (5 seconds
by default). Raw and processed timestamps identify independent latest-frame
samples; they are not aligned measurements of AEC attenuation, and a sampled
peak below full scale does not exclude clipping between samples. No PCM is
recorded and the diagnostic does not change microphone gain or AEC settings.

Compare the same spoken wake phrase during idle, normal-volume playback and
low-volume playback. A successful low-volume interruption demonstrates that
the playback wake path can work; it does not by itself distinguish acoustic
masking, nonlinear distortion and excessive echo suppression. Keep arbitrary
speech admission separate from the explicit wake-word path during diagnosis.

## Bounded realtime follow-up

The reviewed reference profile enables the server realtime lease but disables
arbitrary-speech admission during TTS. Continuous realtime follow-up remains
supported through the local wake quiet-then-speech gate after response drain.
That gate is the only post-TTS path allowed to release same-lease PCM; for a
MANUAL response or a build that disables server realtime, it can instead open
the existing bounded fallback turn:

```text
CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE=y
CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE=n
CONFIG_MOSAICO_WAKE_BARGE_CORRELATION_TELEMETRY=n
CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE=y
CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS=10000
CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MS=512
CONFIG_MOSAICO_WAKE_FOLLOWUP_QUIET_MAX_LEVEL=48
CONFIG_MOSAICO_WAKE_FOLLOWUP_ABS_LEVEL=64
CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_SPEECH_MS=960
CONFIG_MOSAICO_WAKE_FOLLOWUP_MIN_ENERGETIC_MS=480
CONFIG_MOSAICO_WAKE_FOLLOWUP_MAX_GAP_MS=160
CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS=180
```

The wake lease always advances its 60 ms Opus/media clock. An accepted TTS
`START` closes the media gate with an audio-generation, accepted-TTS-generation
and guard-epoch fence. Ordinary TTS playback and its drain therefore carry zero
PCM rather than microphone echo. A normal drain creates a new exact guard token
and enters `FOLLOWUP_GUARDED`; the voice media pump has no energy-based path
back to `OPEN` and continues sending zeros at every cadence slot.

The board binds that token to the local wake follow-up gate. The reference
profile first requires 512 ms of post-AFE quiet, then 960 ms of qualified speech
within a 1280 ms candidate window; VAD gaps up to 160 ms may bridge the
candidate without adding speech duration. Quiet alone, continued pure TTS and
environmental sound must leave the token guarded and must not produce another
cloud user turn. If speech begins before the quiet interlock, it is suppressed
and the user must pause and repeat. Only the matching speech callback consumes
the token, rewinds to a clamped retained post-AEC boundary, and admits that
interval on the existing audio generation. No second listen/start or audio
lease is opened. XiaoZhi server VAD still owns the cloud utterance boundary,
while the local endpoint and bounded post-roll limit uploaded PCM. The normal
follow-up allowance is 10 seconds, followed by a bounded 6-second grace for the
server's final STT/control receipt. Activity may move the idle deadline but
never resets or extends the 180-second hard cap; an answer already draining may
reach its safe boundary.

The arbitrary-speech gate remains available only as an experimental opt-in. If
enabled, it needs a live aligned reference, reply-specific calibration and
256 ms of eligible speech within 448 ms with no eligibility gap longer than
96 ms. That may produce a local `BEGIN` fenced to the exact audio, accepted-TTS
and guard generations; rewind is clamped to both the suppression boundary and
the retained-ring floor, and the local `END` adds 20 ms of post-roll, zero-pads
the last media frame and returns to `WAIT_RESPONSE`.
Those mechanics are tested, but current enclosure evidence does not establish
a safe pure-TTS/double-talk discriminator. Synchronous normalized-correlation
telemetry also remains off: it did not separate those classes and consumes a
material part of the capture deadline. Enabling either feature requires new
finished-enclosure evidence across supported volume, distance and direction.

During an active REALTIME lease, the quiet-then-speech gate owns only local
qualification and endpointing; it never opens a second cloud audio generation.
Its exact token admits the retained same-lease interval described above. In a
MANUAL or realtime-disabled conversation, the same gate may instead open a
fresh bounded MANUAL generation. These two paths share acoustic thresholds but
not cloud-session ownership.

## Lock-key hands-free turn

The lock key's hands-free hold posts `mosaico_wake_request_manual_turn()`. The
AFE fetch task admits it through the automatic-origin path a wake-word
detection uses, behind its own gate. `board_voice` publishes two gates that
share the phase, service and turn-owner conditions and differ only in the
product permission: the wake-word gate (`mosaico_wake_set_voice_ready()`, which
also arms WakeNet) follows `voice_allowed(WAKE_WORD)`, and the lock-key gate
(`mosaico_wake_set_manual_turn_ready()`) follows `voice_allowed(MANUAL_PTT)`. A
product that denies the wake word keeps WakeNet off and still serves the hold;
deny `MANUAL_PTT` as well to keep a mode silent.

The admitted request reaches the board as `MOSAICO_WAKE_EVENT_MANUAL_TURN`, and
the conversation it opens, follow-ups included, stays governed by the manual
permission. The runtime republishes both permissions after every product and
voice event (`mosaico_hw_set_manual_voice_allowed()`); revoking the wake word
ends only wake-word conversations, and revoking manual turns only lock-key
ones. With server realtime enabled, the local VAD endpoint releases only the
initial capture slot and hands the encoder cursor to the continuous lease. The
request carries a 1.5 s TTL so it survives the settle window of a conversation
the same press just cancelled; a cancel drops it. Explicit hold/release PTT uses
the separate MANUAL origin.

## Resource policy

- PCM history, incoming Opus slots, protocol queues, and ordered turn slots are
  allocated in PSRAM with no internal-memory fallback. The history is one
  two-second ring; a turn transmits only samples at or after its consent
  boundary.
- AFE uses `AFE_MEMORY_ALLOC_MORE_PSRAM`; its dedicated 4 KiB fetch-task stack
  is also PSRAM-backed. The capture task remains the only I2S reader, uses an
  8 KiB internal stack for the inline AEC call chain, and assembles ESP-SR feed
  frames in one small PSRAM buffer. Hardware lifetime telemetry measured
  3896 bytes free at the capture high-water mark; a 4 KiB stack is unsafe.
- The voice owner controls the chat lifecycle and audio uplink. The MCP worker
  may read the scoped vision configuration while its request is current.
- MQTT control plus UDP audio is preferred when the service offers both
  transports, matching the official `xiaozhi_chat` application and
  `esp_xiaozhi` transport selection. WebSocket remains the capability fallback.
  UDP has lower media overhead but no delivery, ordering or backpressure
  guarantee. `ESP_ERR_NOT_FINISHED` marks a transient frame boundary: pressure
  and bounded mutex/admission exhaustion are known-unsent, while delivery can
  be indeterminate after generation reconciliation. The UDP SDK retries only
  known-unsent transient socket errors, with at most three nonblocking attempts
  within a 48 ms budget and bounded mutex waits. The owner drops the frame
  on return of `ESP_ERR_NOT_FINISHED`. A finite MANUAL upload may lose at most eight
  non-final 60 ms frames and fails closed on a missing tail; a continuous
  REALTIME pump counts and skips transient losses on its absolute media clock,
  without that cap. Allocation, encode, encryption, short-send and
  non-transient transport errors retire the current audio session instead of
  being hidden from the UI, without deinitializing the chat object from the
  send-return stack, which keeps the SDK's reconnect owner.
- HTTP information and fallback WebSocket network operations use 5-second
  operational timeouts. MQTT uses the upstream 90-second keepalive. DNS and
  the pinned upstream 10-second server-hello wait are not strict end-to-end
  deadlines.
- Voice and capture task stack high-water marks are exported through board
  telemetry and are release-gated together with internal heap headroom.
- Each realtime session summary reports `guarded`, the number of 60 ms frames
  containing full or partial zero fill, and `barges`, the number of qualified
  same-lease PCM admissions. `barges` must remain zero throughout TTS, response
  drain, quiet-only and ambient-noise trials; an accepted post-TTS follow-up
  increments it, as does an explicitly enabled experimental in-TTS barge. These
  counters do not replace audible echo and interruption checks.
- Full-duplex I2S uses six 240-frame DMA descriptors per direction (90 ms at
  16 kHz). This restores the Mosaico/XiaoZhi playback jitter headroom and uses
  12.5 KiB more internal DMA SRAM than the former four-by-160 configuration;
  all large voice queues remain PSRAM-only.

### Initial recognition window

The first realtime turn normally waits six seconds for a server receipt
after transitioning to the continuous stream. A successfully delivered,
unguarded frame with mean absolute PCM magnitude of at least 128 can leave
up to three seconds for recognition, capped at twelve seconds from that
transition. This grace does not admit a turn, override a transcript, extend
the overall response deadline, or change silent follow-up and playback gates.

## Protocol and MCP tools

The vendored [XiaoZhi 0.2.0 and MCP C SDK 2.2.0 sources](https://github.com/espressif/esp-iot-solution/tree/ad93efba5bdae662a7cffaff1fc113b7fa7bf393/components)
support the 2026-07-28 discovery flow, pagination and legacy clients. The SDK
allocates session, request and subscription data on demand. Long-lived tool
and property descriptors prefer PSRAM, with an ordinary heap fallback. Allow for the
connection response buffer and on-demand 16 KiB PSRAM worker stack when
measuring heap savings. The worker processes requests serially off the receive
callback, with four queue slots and a one-second idle retirement timeout.
The voice owner retains its 15-second tool activity limit. A slow combination
of user confirmation, camera startup and HTTPS can exhaust this budget.
A long HTTPS operation can delay other tools. Keep product callbacks short.
The `Registered MCP tool` log lines list the available names at INFO level.
The bounded replay history and generation checks prevent old calls from
being replayed into a new audio session. They cannot guarantee exactly-once
delivery across restarts.

UDP health probes require negotiation. The first authenticated probe runs
alongside normal media, with retries at 1 and 3 seconds and failure at 5
seconds from the **start of the probe round**. After a valid response the
next round starts in 15–16.5 seconds. A fault between rounds may take longer
than five seconds to detect. Legacy servers continue without probes.
The receiver checks packet size, stream ID and sequence before in-place
decryption. WebSocket supports v1, v2 and v3 framing. Retain the original
device identity and test existing bindings before testing new provisioning.

### Product integration

Add [product_tools.c](../examples/product_mcp/product_tools.c) to the product
sources and include its [header](../examples/product_mcp/product_tools.h).
Set `.mcp = &tools` in the existing board product configuration (ABI 3).
For a two-face clock with settings and motion support, use static storage.

```c
static product_voice_hooks_t hooks = {
    .home_styles = 2,
    .settings = true,
    .motion = true,
};
static const mosaico_board_mcp_config_t tools = {
    .register_tools = product_register_voice_tools,
    .user_context = &hooks,
};
```

The sample also supports application callbacks for a timed rain track, cached
tide data and a confirmed album capture. Unset hooks omit those tools. The
application supplies media and data. Use `mosaico_board_mcp_add` to transfer
ownership of property descriptors. Use `mosaico_board_mcp_dispatch` from a
worker to copy up to 128 bytes of command data to GSP. Avoid pointers into
request memory. The UI handler may enqueue work and acknowledge submission.
Keep blocking I/O off the UI thread.

### Search

The default `CONFIG_MOSAICO_SEARCH_CLOUD` keeps all credentials on the bridge
and registers no device search tool. Follow the [official agent MCP bridge
setup](https://docs.xiaozhi.me/zh/mcp/examples/web-search.html) in its FastMCP
environment. Configure `MCP_ENDPOINT` and either `TAVILY_API_KEY` or
`FIRECRAWL_API_KEY` in the service environment. Set `MOSAICO_SEARCH_PROVIDER`
to `tavily` (default) or `firecrawl`. Start the bridge with the full path to
[the stdio tool](../tools/xiaozhi_web_search.py).

```sh
python mcp_pipe.py /absolute/path/to/mosaico-idea-sdk/tools/xiaozhi_web_search.py
```

To verify the integration without credentials, run
`python3 tools/test_xiaozhi_bridge.py` in the bridge's MCP Python
environment. This starts real stdio clients and servers with local provider
fixtures. It exercises discovery, Unicode queries, HTTP failures and response
limits. A successful run does not verify API credentials or cloud routing.

For direct search, disable the duplicate agent tool and select exactly one
of `sdkconfig.tavily.defaults` or `sdkconfig.firecrawl.defaults`. Provision the
chosen key through `mosaico_board_mcp_set_search_key(key)` from a trusted local
setup path. An empty string erases that provider's key. Renew the MCP engine
after provisioning or erasure. With no key, discovery omits the tool. The
development profile stores keys in unencrypted NVS (`mosaico_search`).
Keep production credentials on the bridge when device storage is unprotected.
Never include a key in source, firmware defaults, console logs or voice input.

`self.tavily.web_search` and `self.firecrawl.web_search` accept up to 400 UTF-8
bytes per query and return at most three sources. Direct search uses the MCP
worker, HTTPS with no redirects, an 8-second HTTP budget and a 16 KiB response
limit. Treat returned text as untrusted search results.

### CameraBoard

Use `sdkconfig.camera.defaults` on ESP32-S31. Only the left slot is supported
at boot. A product that provides its own subboard configuration takes priority.
Power down before changing boards. The driver validates the EEPROM signature,
type 7 and three CRC blocks, then checks the DVP format of the detected OV3640
or SC101IOT. The selected modes are 1024×768 UYVY at 25 fps on OV3640 and
1280×720 UYVY at 25 fps on SC101IOT. Absent or unsupported hardware exposes
no camera tools.

The BSP selects I2C0 on v1.0 or I2C1 on v1.2. D0–D7 use GPIO 16, 15, 33, 4,
14, 12, 18, 13. VSYNC, DE, PCLK, reset and power-down use GPIO 55, 19, 17,
53 and 48 respectively. The board owns active-high standby on GPIO48 for
both modules. The board drives reset low for at least 10 ms, then high
for at least 20 ms before SCCB access. Both control pins are disconnected
in the generic sensor driver. After checking the chip ID, the SC101IOT
path selects zero PCLK delay in register `0x3640`. The OV3640 path skips
this register. Restore standby before returning GPIO14 to EEPROM addressing
after DVP use.
GPIO33 excludes USB Serial/JTAG. Keep the ESP-Iris native TinyUSB transport.
GPIO34 is the active-low flash output for `self.camera.set_flash(enabled)`.

`self.camera.take_photo(question)` prompts for a fresh action-key press within
five seconds of each request. The system voice card keeps the instruction
visible while waiting. A product with its own voice UI receives the usual
toast. Timeout cancels the capture. The UI shows capture status. Modern requests use `me.xiaozhi/vision` scoped to that call.
Legacy sessions can supply the initialization configuration. A legacy
`http://` URL with a plain host and no explicit port is upgraded locally
to `https://` before the first network request. The server must support
verified TLS on the same host. There is no fallback to plaintext or redirects. Capture is on demand with PSRAM frame and
JPEG storage (512 KiB JPEG limit), segmented HTTP writes with a known body
length, and an 8 KiB reply buffer. The firmware does not persist JPEGs or
vision tokens. The remote service receives the image and question.
INFO logs record the negotiated frame dimensions, cancellation, JPEG byte
count, capture time and total time without logging the query or response.

### Idle notifications and expressions

`CONFIG_MOSAICO_VOICE_NOTIFY` enables idle-only `notify` playback when the
server sends it. The `audio_url` must use HTTPS on `CONFIG_MOSAICO_NOTIFY_DOMAIN`
(default `xiaozhi.me`) or a subdomain, with a path and no explicit port or
redirect. Configure the trusted CDN domain for your deployment. The player
accepts a JSON envelope up to 6144 bytes, mono Ogg Opus up to 2 MiB and
180 seconds, and up to 24 subtitle entries with integer `start_ms` and `text`
up to 159 UTF-8 bytes. Captions follow the product stream playback position.
Wake and key events cancel playback. Test cancellation during network stalls.
The GSP card renders LLM emotions as text expressions on a display copy,
leaving stored conversation text unchanged.

## Build profiles and performance measurements

Start with an exported ESP-IDF environment. Each profile needs its own fresh
build directory because ESP-IDF caches `sdkconfig`. For example, select
CameraBoard plus direct Tavily search with this command.

```sh
RUNNER=skills/idf-low-noise-build/scripts/idf_low_noise_build.py
python3 "$RUNNER" --project . build --build-dir build-camera-tavily \
  -D 'MOSAICO_SDKCONFIG_OVERLAYS=sdkconfig.camera.defaults;sdkconfig.tavily.defaults'
python3 tools/verify_sdkconfig.py build-camera-tavily/config/sdkconfig.h \
  --profile application
```

The component manager resolves `esp_video` only for the camera profile.
Profiles share the checkout's `managed_components` and `dependencies.lock`.
Run builds serially and reconfigure the default profile before committing its
lock. Keep a copy of any required build outputs before switching profiles.

Use `sdkconfig.voiceperf.defaults` on **both** measurement builds to enable
telemetry. Add at most one audio overlay to the candidate using the same
semicolon-separated CMake option. Default audio is mono 16 kHz, 24 kbps CBR,
three 60 ms packets of initial buffering, a 512 ms quiet gate and 960 ms
qualified follow-up speech.

| Candidate overlay | Single change | Check |
| --- | --- | --- |
| `sdkconfig.dtx.defaults` | Enable Opus DTX | Silence bytes, first phoneme, continuous session |
| `sdkconfig.vbr.defaults` | Enable Opus VBR | Uplink bytes and peak packet size |
| `sdkconfig.prebuffer.defaults` | Start at two packets | First audio, underruns and jitter |
| `sdkconfig.decode24.defaults` | Decode at 24 kHz with FIR conversion to the existing 16 kHz output | CPU, audio quality, AEC timing |
| `sdkconfig.followup.defaults` | Require 704 ms of speech | Short replies, false positives from playback and noise |

Build the camera and telemetry profile with the default audio settings in a
fresh directory. Check the Recovery plan before installing on a test board.

```sh
python3 "$RUNNER" --project . build --build-dir build-accept \
  -D 'MOSAICO_SDKCONFIG_OVERLAYS=sdkconfig.camera.defaults;sdkconfig.voiceperf.defaults'
python3 tools/migrate_to_utils_recovery.py --check-build --application-build build-accept
python3 tools/xiaozhi_perf.py --summary run.ndjson
python3 tools/xiaozhi_perf.py --check baseline.log candidate.log
```

Use a console log or ESP-Iris NDJSON export from one target per run. The tool
deduplicates overlapping Gateway events. `--summary` counts observed tools,
wake uplinks, closed realtime streams and camera outcomes even without a
completed wake. `--check` requires completed samples in both logs. It fails
if either nearest-rank P50 or P95 improves by less than 15%, the reported
minimum internal heap falls below 32 KiB, or the smallest observed largest
internal block falls below 24 KiB. These are acceptance targets. The
`wake_first_pcm_ms` interval ends at the first successfully submitted PCM
block and excludes speaker latency. Record failures and cancelled turns
separately. Log SRAM under load throughout the run. Compare the same hardware,
network, prompts and telemetry on the previous and candidate firmware.

### Hardware diagnostic profiles

For a dedicated XiaoZhi product, configure a fresh build directory with
`-D MOSAICO_WITH_ESP_CLAW=OFF`. This omits the ESP-Claw runtime, management
server and NAND mount. It keeps ESP-Iris, GSP, the scheduler, both sensors
and the same audio path when used with the camera profile above. The
reference build continues to include ESP-Claw.

`sdkconfig.voiceheap.defaults` is an optional single-variable memory
experiment for this dedicated build. It changes the internal allocation
reserve from 48 to 32 KiB. This redistributes capacity between heaps and
can lower the largest contiguous DMA block. Leave Wi-Fi buffer counts,
USB FIFOs, I2S, AEC, task stacks and the audio settings unchanged. Use the
same profile on both sides of an audio comparison. Example build:

```sh
python3 "$RUNNER" --project . build --build-dir build-voice-camera \
  -D MOSAICO_WITH_ESP_CLAW=OFF \
  -D 'MOSAICO_SDKCONFIG_OVERLAYS=sdkconfig.camera.defaults;sdkconfig.voiceperf.defaults;sdkconfig.voiceheap.defaults'
```

Compare `MEM start` at each phase and `MEM heap` after startup, under TLS
load and during actual playback and capture. The lifetime minimum is the
sum of per-heap low watermarks, which can occur at different times. Check
largest blocks and driver errors as well. See [memory qualification](SRAM-OPTIMIZATION.md)
before selecting a production configuration.

For bench testing only, add the needed diagnostic overlays after
`sdkconfig.voiceperf.defaults`. Always use a separate build directory.

- `sdkconfig.mcptest.defaults` starts a local MCP engine 25 seconds after
  board startup. It queries the current settings and sends 50 volume and
  50 brightness commands through the real UI, each with an immediate replay.
  Setters reapply current values and show the HUD. Leave controls alone
  until `Device replay PASS pairs=100 applied=100`. Changing either setting
  causes the test to stop. The test does not send requests to the cloud.
- `sdkconfig.udpdrop.defaults` discards replies to the first negotiated
  XiaoZhi UDP probe on this board. Check the three attempt timestamps, a
  `UDP probe close_ms` near 5000, a positive `suppressed` count and
  `udp_probe_timeout`. A server without this capability produces no sample.
  This diagnostic intentionally breaks the initial warm media session.
- `sdkconfig.cameratest.defaults` also requires `sdkconfig.camera.defaults`.
  On a dedicated test board in a non-sensitive scene, ask XiaoZhi to take a
  photo and identify the colors. This build displays a test notice and
  captures three frames locally without a key press. It checks the encoded
  JPEG boundaries and wipes the output after each capture. Only a generated
  pattern and a fixed question go to the vision service. Check each
  `Local camera test` result separately from the reply (red, green, blue).
  This test cannot establish optical quality or confirmed real-image upload.

Reinstall the regular build without diagnostics for normal use. Check the
three generated `CONFIG_MOSAICO_BOARD_DEV_*` test flags are absent and verify the
new Boot ID and ELF hash. `tools/xiaozhi_perf.py --summary` extracts the
replay, loss-test and camera reports. `local_camera_checks` and
`synthetic_vision_checks` are separate from `photo_successes`.
ESP-Iris early console rows can have a null
`boot_id`. Correlate those captures with the Gateway status for that boot.

### WakeNet model capacity

The pinned ESP-SR 2.4.6 bundle has no WakeNet10 model. The current `model`
partition holds 393,216 bytes. For a separate feasibility check, ESP-SR
[revision 7cbae15](https://github.com/espressif/esp-sr/tree/7cbae1567e854f8e5f667a0bfdb35c4d772fe21a)
declares version 2.6.2. Its [model selector](https://github.com/espressif/esp-sr/blob/7cbae1567e854f8e5f667a0bfdb35c4d772fe21a/model/movemodel.py#L55-L80)
chooses the `p2` data and metadata files for ESP32-S31. The [packer](https://github.com/espressif/esp-sr/blob/7cbae1567e854f8e5f667a0bfdb35c4d772fe21a/model/pack_model.py#L84-L110)
adds 120 bytes for a single two-file model. The following estimates use the
verified upstream file lengths. The WakeNet9 size is from the built image.

| Single wake model | Image bytes | Fits the current partition |
| --- | ---: | --- |
| WakeNet9 (reference) | 291,042 | Yes |
| [WakeNet10 你好小智](https://github.com/espressif/esp-sr/tree/7cbae1567e854f8e5f667a0bfdb35c4d772fe21a/model/wakenet_model/wn10_nihaoxiaozhi) | 845,371 | No, exceeds by 452,155 |
| [WakeNet10 Mosaico](https://github.com/espressif/esp-sr/tree/7cbae1567e854f8e5f667a0bfdb35c4d772fe21a/model/wakenet_model/wn10_mosaico) | 803,447 | No, exceeds by 410,231 |

Keep WakeNet9 for this upgrade. WakeNet10 requires a separate dependency and
storage migration, Recovery compatibility checks, and acoustic measurements
of latency, misses and false activations on each board revision.

## Verification

For local voice changes, run the lifecycle and relevant fast simulator checks:

```sh
python3 tools/test_voice_lifecycle.py
python3 tools/check_dev.py --sim --tests 'voice|wake|ptt'
```

Use the full simulator baseline for release acceptance as described in
`DEVELOPMENT.md`. For device-code changes, build incrementally and inspect
the pinned device configuration:

```sh
source ~/.cache/mosaico/esp-idf-188e3e55bb20/export.sh
RUNNER=skills/idf-low-noise-build/scripts/idf_low_noise_build.py
python3 "$RUNNER" --project . build
python3 tools/verify_sdkconfig.py build/config/sdkconfig.h \
  --profile application
```

After the default build provides the managed cJSON source, run the offline
protocol, tool, simulator and patch checks. Use the host dependencies pinned
in [tools/ci/requirements.txt](../tools/ci/requirements.txt) for the GSP gates.
With cJSON present at CMake configuration time the fast simulator tier also
runs `voice_xiaozhi_upgrade`, `voice_mcp_arguments` and `voice_xiaozhi_wire`.
The wire test compiles the real MCP C SDK and board callbacks, with host
implementations of the RTOS and hardware interfaces. It exercises legacy
initialization, modern discovery, pagination across a reduced response budget,
100 commands with immediate duplicates, reminder replay and session changes.
It checks the 4 KiB reference tool-list budget, adds 32 automation rules,
walks all pages, tests storage failures and drives the door-to-lamp example.
The board store test also restores a full rule book across process restarts.
The camera fixture exercises the V4L2 capture and cleanup code with simulated
frames of both configured formats. It injects failures at each acquisition
step and repeats the capture. Confirm optical output on both sensors.
Set `MOSAICO_TEST_SANITIZE=1` with a compiler supporting AddressSanitizer and
UndefinedBehaviorSanitizer to check the wire test for memory errors.

```sh
python3 tools/test_xiaozhi_upgrade.py
python3 tools/test_xiaozhi_wire.py
python3 tools/test_mcp_tool_arguments.py
python3 tools/test_system_mcp.py
python3 tools/verify_vendor_sources.py
python3 tools/check_dev.py --sim --all --no-skip
```

Before release, exercise 100 valid control calls with duplicate request IDs
and confirm no duplicated operations. Include invalid arguments, an occupied
or stalled UI and reconnects. Block UDP replies during a negotiated probe,
then restore the network. Test both search providers, errors and credential
erasure. On each camera test no-board boots, declined and confirmed photos,
repeated capture, failed uploads, recovery, flash and ESP-Iris access.
Check real server discovery, notification captions, expression cues and
wake/key preemption. Run 20 cold boots and at least one hour of simultaneous
display, voice and network activity. Target minimum free internal SRAM of
32 KiB and a largest free internal block of at least 24 KiB.

Check the live partition table and Recovery version before updating. A Claw
layout with `ui_apps`, `system` and a 24 KiB NVS needs a
[layout migration](recovery-first-workflow.md#first-provisioning-or-migration)
even when the Recovery partition and application start address already match.
An application-only voice change on a matching layout installs with `python3 mosaico.py iris
app-update`. A WakeNet model change also changes the separate `model`
partition (384 KiB; the build fails when the packed models exceed it), so it
installs with a System Update, which includes the built model image
(`docs/recovery-first-workflow.md`, "Partition table or resource changes").

Hardware acceptance must cover provisioning, activation, quick tap, two rapid
turns, near/far-field `你好小智` from front/left/right, echo-only playback,
microphone unplug/fault recovery, Wi-Fi loss/reconnect, factory reset, and three
telemetry windows with no gate violation. For realtime conversation acceptance,
require exactly one `mode=realtime` start after the wake word, then complete at
least three consecutive questions without another start or audio-generation
open. While TTS is audible, first verify that echo-only input leaves the media
gate guarded and does not create a cloud turn. Arbitrary speech over the reply
must also remain guarded with no same-lease barge admission. Test the explicit
`你好小智` interruption separately and require it to stop the old reply and open a
fresh wake-originated conversation; run separate physical PTT coverage and
require `mode=manual`.

After an ordinary response drain, verify that the uplink remains zero-filled
through more than 512 ms of quiet: quiet alone must never open PCM. Continue
with pure reply playback and representative environmental sounds and require no
second cloud user transcript. Then establish 512 ms of quiet and provide at
least 960 ms of qualified speech; only that matching local gate event may admit
the retained pre-roll. Also start one question too early, verify that it remains
suppressed, pause, and repeat it after the quiet interlock. The successful
follow-up must stay on the same audio generation without another listen/start.
Confirm silence closes only after the 10-second follow-up window plus bounded
6-second final-receipt grace and that activity does not move the 180-second hard
deadline. Explicitly dismiss during listening, and exercise the same local gate
thresholds in the MANUAL or realtime-disabled fallback. None of these device
checks is considered passed until its ESP-Iris Gateway log/status evidence and
audible behavior are recorded. The normal realtime sequence includes:

```text
wake uplink started mode=realtime
wake uplink entered continuous realtime stream ...
TTS stop
realtime response drained; local follow-up guarded token=...
same-lease follow-up armed generation=... token=... timeout=... ms
same-lease follow-up speech generation=... request=...
realtime follow-up PCM admitted token=... request=... rewind=...
... follow-up TTS on the same audio generation ...
realtime session ended reason=idle follow-up timeout ... guarded=... barges=...
```

Inspect Gateway logs for AFE failure, wake, protocol, generation and stack
telemetry while exercising both physical PTT and acoustic wake paths. Keep raw
serial closed while Gateway owns USB, and preserve the queried Device ID,
new Boot ID, and healthy status with the evidence.
Cloud activation, AEC convergence, server VAD behavior and speech quality cannot
be proven by the desktop simulator alone.
