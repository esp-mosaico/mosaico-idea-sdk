# Mosaico IDEA SDK product architecture

Mosaico IDEA SDK is the shared system layer for Mosaico products. A
product is an independently buildable project that imports the baseline; it is
not a fork of the runtime. Changes to system gestures, settings, provisioning,
voice and board drivers therefore reach every product through a baseline
upgrade.

The public `mosaico_*` APIs, `MOSAICO_*` build variables and
`third_party/mosaico-idea-sdk` submodule path are the stable integration
namespace. Product integrations must keep those identifiers and use
Mosaico IDEA SDK as the visible platform and hardware identity.

## Product contract

ESP-GSP is the framework's only UI. The product ABI keeps the product's
definition (modes, styles, themes, copy, callbacks and services). Board startup
validates and runs the supplied descriptor; NULL selects the reference
firmware's placeholder product. ABI v3 links one product fragment per mode
(one to six) into that same scene beneath the system chrome and overlays.
The manifest's `ui.gsp` declares a namespace, ordered fragment paths and font
and tile budgets. The linker prefixes product objects and generates
`mosaico_system_product.h` with typed product binding helpers. Product code
does not receive system object identifiers. Product event hit containers are
hidden while system overlays own input, preserving the product's pixels and
each target's original enabled state. Reserved Home, status and Back regions
are also checked at build time.

A product may attach a namespaced container to `parent_name: "panel"` in
one fragment to fill the Control Center's `(12, 64)..(468, 384)` content slot.
Its descendants stay after the drawer in paint order. Use a separate call
callback from Home controls: generated scope membership admits panel events
only on the settled main sheet, and Home events only while content owns input.
Hidden visual ancestry disables the corresponding transparent hit child;
visibility writes are cached and reset when the runtime initializes.

On the serialized owner, `mosaico_rt_set_rounded_glass_layout(true)` selects
the 480px R82/4px cover-glass layout for status edges, the notification entry
and tutorial footer. The default square layout is unchanged. Shared voice
products may queue a local answer with `mosaico_rt_product_voice_answer()`;
the next runtime tick presents it after the incoming transcript completes.
`mosaico_rt_product_voice_interrupt()` dismisses a shared transcript as well
as an active turn before the product shows its own confirmation. Dismissed
turn events cannot reach product control callbacks until a new wake/start.

ABI v3 retains the lifecycle and bounded service APIs and adds scene composition:

| Need | Shared implementation | Product responsibility |
|---|---|---|
| System UI and input | Global gestures, panel, HUD, sleep, keys, PTT and optional setup pages | Content hit targets and optional consumed gestures |
| Data delivery | Fixed-size copied events, coalesced invalidation and dispatch on the runtime's task | Latest-value model and background fetch tasks |
| Rendering cadence | Per-product frame interval from 16 ms to 60 s | Dirty-region rendering and animation policy |
| Navigation | Validated mode/style/theme/brightness/volume APIs | Business rules deciding when to navigate |
| Persistence | Product-id isolated, schema-versioned, CRC-protected NVS blob; asynchronous save | State schema, defaults, validation and migration |
| Time and network | Optional SNTP/timezone, network snapshots/events, ref-counted realtime leases and reusable SoftAP routes | API credentials, market/weather providers and product configuration |
| Sensors | 50 Hz latest-value acceleration and AFE/raw audio-level snapshots, plus `mosaico_board_product_post_sense()` for product-classified events (`MOSAICO_SENSE_BLOW`, `MOSAICO_SENSE_PICKUP`, …) delivered with the same dispatch and modal gating as board-classified senses | Tilt, shake, blow or pickup semantics and thresholds |
| Timers and reminders | Default countdown, six saved reminders, due XiaoZhi speech, automatic dismissal and independent NVS; [public APIs and tools](SCHEDULING.md) | Content, optional UI and product-specific actions |
| XiaoZhi tools | Default `self.reminder.*` / `self.timer.*` tools plus reconnect-safe product registration hook | Additional tool schemas and bounded commands posted to the product owner |
| Product audio | Short PCM effects plus one bounded 16 kHz mono ambient stream with shared voice/wake focus | Decode and mix in a product owner; write fixed 20 ms periods and close synchronously |
| Simulation/tooling | Host board services, manifest validation, project generator and the real GSP runtime (`--product DIR`) | Portable callbacks, simulator providers and deterministic product scenarios |

Projects use `mosaico_product_descriptor_t`, `mosaico_board_config_t` and
`mosaico_board_start_ex()` to start the shared board and GSP runtime.

## Ownership model

```text
product project
  product.json + content/ + assets/
  product descriptor, content adapter and GSP fragments (ABI v3)
  product model, data providers and business policies
  product settings state and SoftAP API/page
          |
          v
mosaico_board
  display/touch/audio/AFE/IMU/network/NVS/SNTP owner tasks
  copied event queue and latest-value service snapshots
          |
          v
mosaico_core
  versioned product ABI and all shared system interaction
          |
          v
ESP-GSP / ESP-IDF / reviewed ESP32-S31 Mosaico BSP
```

Background product tasks never call GSP or `mosaico_rt_*`. They publish an immutable model
snapshot, then call `mosaico_board_product_invalidate()` or post a small copied
`mosaico_product_event_t`. The event payload is intentionally limited to 96
bytes: it carries a generation, status or compact value, not an entire market,
weather or animation frame. Product callbacks run serialized on the runtime's
task (GSP's render task) and may safely update their product state. Callback
code must not depend on task identity.

The system scheduler's copied `mosaico_rt_schedule_submit/poll/abandon` mailbox
and `mosaico_rt_scheduler_snapshot` are explicit worker-safe exceptions; see
[System timers and reminders](SCHEDULING.md).

A product that draws through native GSP Canvas callbacks may create a bounded
GSP timer on its borrowed UI handle when a held contact or control-center
surface pauses `on_frame`. `mosaico_rt_now_ms()` uses the same guarded timebase
as product events. `mosaico_rt_pointer_sample()` returns the latest clamped
screen sample without claiming the contact; it does not grant permission to
process input under system overlays or in reserved edge regions. Keep GSP's
pointer observer owned by the framework. Stop product timers during teardown,
and keep callback data alive until native Canvas use has ended.

Startup restores the optional product-state blob before creating the UI. A
configured state requires a product descriptor and a working store; invalid
state configuration fails startup. The first render tick builds the system
surfaces, calls `on_start()`, then performs the first `content_update()` before
dispatching queued input or product events. The board waits for that render
tick before starting audio, IMU and voice. Subsequent saves copy the current
state into the NVS worker's queue.

The descriptor and every pointer in the board configuration must remain valid
for the firmware lifetime. Product-state mutation and a subsequent
`mosaico_board_product_state_save()` must use the same product-owned lock or owner
task. A portal callback runs on the HTTP server task and must post work instead
of touching the UI or mutable product state directly.

The optional MCP registration callback runs on the voice owner once for every
new MCP engine, before XiaoZhi chat initialization. A registration error
destroys that engine and leaves the existing reconnect policy responsible for a
clean retry. Registered tool callbacks do **not** run on the product owner or
the runtime's task: XiaoZhi dispatches them on its MCP worker. Every tool callback must post
a bounded command to the product owner and return a copied result/snapshot; it
must never mutate the product model, call the UI, or retain reconnect-scoped
engine/tool pointers. The engine owns tools after successful registration.

`mosaico_board_play_product_pcm()` remains the shared short-effect primitive. It
synchronously consumes one 16 kHz mono chunk of 1..960 samples using the
existing PSRAM-backed board playback workspace and allocates no persistent
buffer. It is accepted only when the voice turn is idle and no continuous
product stream is open. Physical PTT and local wake retain audio focus and can
interrupt the call; the caller receives `ESP_ERR_INVALID_STATE` for either
initial contention or an in-flight preemption.

Continuous ambient audio uses the single-session
`mosaico_board_product_audio_stream_*()` API. The format is fixed PCM16 mono at
16 kHz and every write is exactly 320 samples (20 ms). `open()` lazily creates
an eight-period queue and a worker stack in PSRAM only; it does not depend on
XiaoZhi or network readiness and returns `ESP_ERR_NO_MEM` rather than falling
back to internal SRAM. Playback primes three periods. A physical PTT, local
wake or voice turn suspends the stream and clears stale ambient periods exactly
once. While suspended, writes fail with `ESP_ERR_INVALID_STATE`; after focus
returns, the snapshot reports `PRIMING` and the product refills the same live
handle. Generation-tagged handles reject use after close or reopen.

The product owns decoding, gain, crossfade and mixing. Sound effects that may
occur while ambient audio is open must be mixed into its fixed-period stream,
not sent through the short-effect primitive. The writer timeout is capped at
100 ms. `on_stop()` must stop its producer and call `close()`; close wakes any
blocked writer, joins the playback worker and releases the queue/task PSRAM.
If close returns `ESP_ERR_TIMEOUT`, the same handle remains reserved in a
non-writable closing generation because a delayed writer, worker, or focus user
still references it. Retain the handle and all product-owned resources, retry
close after those users exit, and do not complete `on_stop()` or handoff until
cleanup succeeds; report a shutdown failure instead of destroying referenced
state. Shutdown or a later open may reclaim only after locked proof that the
closing generation is quiescent.
One small PSRAM lifecycle mutex remains after the first open until process
reset; retaining it makes concurrent stale-handle rejection safe without using
internal SRAM. Products that never open the stream allocate no dynamic stream
resources.
An open focused stream keeps the AFE playback reference active while WakeNet is
armed; only the AFE fetch owner applies the resulting AEC state change.

Latency-sensitive product traffic uses
`mosaico_board_network_realtime_lease_acquire()` and releases the returned handle
exactly once. Product leases and the voice service's private request are
aggregated, so finishing a quote stream cannot accidentally restore Wi-Fi power
saving while XiaoZhi is still active, or vice versa. There are eight fixed
slots and no allocation. Invalid, stale and duplicate releases fail. Leases
survive station reconnects but are invalidated by board shutdown. The public
calls only post a coalesced event; the default ESP event loop remains the sole
owner that calls `esp_wifi_set_ps()`.

The runtime is a one-shot process-lifetime singleton. `on_stop()` is terminal
and must synchronously quiesce product event producers; it does not permit a
second runtime initialization on another screen.

## Starting a product

Use the [template setup](../examples/product_template/README.md) for build
profiles, baseline pinning and first provisioning. Read `FIELD-NOTES.md` for
product pitfalls.

New products and existing-product migrations follow
`docs/PRODUCT-MIGRATION-480.md`.
Every generated project carries a `MIGRATION.md` evidence ledger; keep its
M0-M6 records with the product rather than relying on an external handoff or
memory of the previous migration.

Create a standalone project rather than copying the repository:

```sh
python3 tools/new_mosaico_product.py \
  --id example-product \
  --name-zh "示例产品" \
  --name-en "Example Product" \
  --version 2.0.0 \
  --output /path/to/example-product
python3 tools/validate_product_manifest.py \
  /path/to/example-product/product.json
```

Normalize delivery copy/layout before treating it as firmware input. This
keeps the product content package as source of truth while failing early on missing
translations, fractional or zero geometry, duplicate IDs and off-screen
regions:

```sh
python3 tools/import_product_content.py \
  --copy /path/to/delivery/copy.json \
  --layout /path/to/delivery/layouts.json \
  --output-copy /path/to/product/content/copy.json \
  --output-layout /path/to/product/content/layout.json \
  --copy-prefix product. \
  --layout-prefix product.
```

Prefixes are optional and select only the product namespace when a delivery
also contains shared system screens. The importer does not clamp or repair
design data: a failed import is a specification issue to resolve with design,
not a reason for firmware to invent coordinates or translations.

`product.json` drives the adapter source, include directory and getter symbols
for both ESP-IDF and the simulator. Its baseline compatibility range and
contract revision must match the selected checkout; changing an arbitrary local
path is not sufficient to declare compatibility. All files below `assets/`
except `.gitkeep` must be declared exactly once.

The GSP product framework generation starts at 8.0.0. Canonical products
use `>=0.9.0`, contract revision 1, scaffold revision 5, and adapter
ABI 3. Scaffold 5 moves products onto the esp-mosaico-utils Recovery and the
`mosaico-retained-test-2m-v2` layout; the template's `MIGRATION.md` lists
the steps from scaffold 3. Older scaffolds keep their historical compatibility
only while pinned to that older generation. A scaffold change requires every
baseline-owned build/configuration input and the exact gitlink in one
versioned migration; a gitlink-only change does not implement a scaffold.

That migration also repartitions each physical device once:
`tools/migrate_to_utils_recovery.py` preserves NVS and writes the pinned
esp-mosaico-utils Recovery, the resource images and the partition table, and
ESP-Iris then installs the application (`python3 mosaico.py iris
app-update`). The app owns only the 7 MiB `ota_0` budget; the 128 KiB
`coredump` partition keeps crash evidence. See
`docs/recovery-first-workflow.md`.

`adapter.board_config_getter` is the optional common board-service entry
point. New products should provide it and return one immutable
`mosaico_board_config_t` whose descriptor, clock, state, portal and MCP pointers
remain valid for the process lifetime. Firmware and the simulator resolve the
same getter, so product sources can use clock/network/motion/audio snapshots,
state persistence, event injection and bounded PCM playback without target
conditionals. Older manifests without the field retain the simulator's
descriptor-only default configuration.
The getter definition may live in `adapter.source` or one declared
`build.common_sources` module; the template keeps it in
`main/product_board_config.c` so rendering and services evolve independently.

The optional `build` object scales a product beyond its adapter without local
CMake forks. `common_sources` compiles portable modules into both targets; use
it for board configuration, state machines and pure data providers.
`firmware_sources` selects device-only C/C++ units, `simulator_sources` selects
host-only providers, `include_dirs` applies to both targets and
`private_requires` adds validated ESP-IDF component dependencies. The adapter
source is automatic and cannot be repeated. Paths must resolve inside the
product root, exist with the expected type and be unique across all source
lists.

Use one product-owned model/command owner for background behavior. Start it
from `on_start()` and make `on_stop()` synchronously stop timers, sockets and
all event producers before returning. Device providers belong in
`firmware_sources`; deterministic host providers belong in
`simulator_sources`; pure state machines and board configuration belong in
`common_sources`. Providers publish immutable/latest-value snapshots and then
post a bounded event or coalesced invalidation. They never call the UI, and HTTP
or MCP workers post bounded commands back to the product owner.

Validated CMake output exposes these fields as
`MOSAICO_PRODUCT_COMMON_SOURCES`, `MOSAICO_PRODUCT_FIRMWARE_SOURCES`,
`MOSAICO_PRODUCT_SIMULATOR_SOURCES`, `MOSAICO_PRODUCT_INCLUDE_DIRS` and
`MOSAICO_PRODUCT_PRIVATE_REQUIRES`. The corresponding `MOSAICO_PRODUCT_*`
variables remain read-only compatibility aliases for scaffold-2 consumers.

Validated CMake output exposes `MOSAICO_PRODUCT_ASSET_FILES` as the ordered list
of absolute asset paths and `MOSAICO_PRODUCT_ASSET_IDS`,
`MOSAICO_PRODUCT_ASSET_TYPES`, `MOSAICO_PRODUCT_ASSET_STORAGE` and
`MOSAICO_PRODUCT_ASSET_SOURCE_SIZES`/`MOSAICO_PRODUCT_ASSET_WORKING_SIZES` as
parallel lists, plus
`MOSAICO_PRODUCT_ASSET_COUNT`,
`MOSAICO_PRODUCT_ASSET_TOTAL_BYTES`,
`MOSAICO_PRODUCT_ASSET_FLASH_BUDGET_BYTES` and
`MOSAICO_PRODUCT_ASSET_FLASH_ESTIMATE_BYTES`. Baseline packaging consumes these
values without rescanning `assets/` or silently accepting undeclared files;
the matching `MOSAICO_PRODUCT_*` names remain compatibility aliases.
Manifest order is the stable mmap index contract; reorder assets only as an
intentional product ABI change. Firmware packaging assigns zero-padded,
uniform-suffix slot names before invoking `esp_mmap_assets`, whose
extension-first sort therefore cannot reorder mixed source formats.

The same validation pass generates `mosaico_product_manifest.h/.c` in the build
directory. These immutable tables are the compiled source of truth for product
id/version, capability mask, localized mode and per-mode style metadata, copy
and layout regions. Firmware calls
`mosaico_product_contract_validate()` before board startup. A descriptor whose
generated contract drifts from `product.json` fails closed with a static reason;
there is no heap allocation. Product UI code reads text and rectangles through
`mosaico_product_contract_text()` and `mosaico_product_contract_region_find()`.
Use `mosaico_product_contract_style_find()`/`_style_at()` for preset labels. Do
not duplicate manifest copy, mode/style labels or coordinates in handwritten C.

All source bytes live in the dedicated `product_assets` Flash partition.
`storage` describes the intended working location after loading or decoding:
`flash` for direct mmap/streamed content, `psram` for a PSRAM-resident working
copy and `internal_ram` only for latency-critical working data. RAM-designated
assets require `working_bytes`: the maximum simultaneous decoded/copied
workspace, which can be much larger than a compressed source. These explicit
reservations are conservatively summed and checked against their product RAM
estimate and budget. Direct-mapped Flash assets omit it or use zero. The
generated `mosaico_product_assets.h` maps logical IDs to indexes, exposes
type/storage/source-size/working-size metadata and supplies
`MOSAICO_PRODUCT_ASSETS_CONFIG_DEFAULT()` plus the C++-friendly
`mosaico_product_assets_config_default()` for `mmap_assets_new()`. The build gate
uses the final packaged image size, including its table/alignment overhead, for
the asset Flash budget. Gateway application OTA does not write this independent
partition; a changed packaged image uses the controlled recovery-first
provisioning path.

The link budget gate also adds the declared internal-RAM asset working set to
the Map file's static internal-RAM occupancy before applying the hard internal
RAM budget. The manifest rejects a PSRAM budget above the board's physical
16 MiB. PSRAM asset working bytes are reported and bounded, but total dynamic
PSRAM still requires a hardware peak, fragmentation and largest-free-block
gate because the linker
cannot observe task stacks, decoder buffers or network allocations.

Product release versions use stable `X.Y.Z` only. Manifest, CMake and changelog
validation reject leading-zero components, prerelease suffixes and build
metadata so release ordering is one unambiguous integer triple.

A typical product adds callbacks only for capabilities it uses:

```c
static const mosaico_product_ops_t product_ops = {
    .on_start = product_start,
    .on_stop = product_stop,
    .on_event = product_event,
    .on_tap = product_tap,
    .on_frame = product_frame,
    .on_voice = product_voice,
};

static const mosaico_product_descriptor_t product = {
    .abi_version = MOSAICO_PRODUCT_ABI_VERSION,
    .struct_size = sizeof(mosaico_product_descriptor_t),
    .legacy_ui = &content_adapter,
    .ops = &product_ops,
    .context = &product_context,
    .capabilities = MOSAICO_PRODUCT_CAP_EVENTS |
                    MOSAICO_PRODUCT_CAP_TAP |
                    MOSAICO_PRODUCT_CAP_FRAME |
                    MOSAICO_PRODUCT_CAP_VOICE,
    .policy = {
        .frame_interval_ms = 33,
        .manual_ptt_policy = MOSAICO_PRODUCT_MANUAL_PTT_DEFAULT,
    },
};
```

Product-side interaction code uses `mosaico_touch.h` instead of restating the
design constants. `mosaico_rect_hit()` tests a press against the spec minimum
tap target of a chip or label, so a 32 px visual answers a 59 px finger;
`mosaico_rect_contains()` and `mosaico_rect_contains_padded()` are the exact
and padded forms. `mosaico_touch_tap_area()`
is where `on_tap()` can arrive at all: a release inside the bottom Home strip
is never delivered as a tap, so a product control that must answer every press
has to sit above `MOSAICO_SPEC_HOME_ORIGIN_Y`. `mosaico_touch_content_area()`
is where a vertical drag is the product's; presses that start in the status
bar, the Home strip or the two 48 px edge bands are system gestures. The
The retired object helpers are not part of the public API; on GSP a control's
pressed feedback is defined by its scene.

`on_gesture()` events carry an `outcome` beside `handled_by_system`:
`CONTENT` (the product's to consume), `COMMITTED` (the runtime changed page,
went Home or opened the control centre), `REBOUNDED` (classified as a system
drag, released below the threshold, nothing changed) and `ADJUSTED` (an edge
band changed brightness or volume). The rebounded case closes a dead band: a
press that slid past the 20 px axis lock but not past the commit distance
reaches neither `on_tap()` nor a navigation, so a product drawing its own
controls under the press origin opts into `receive_system_gestures` and answers
`mosaico_gesture_rebounded()` events as the press they were.
`mosaico_gesture_swipe()` and `mosaico_gesture_style_step()` read direction
and travel against the spec thresholds.

The action key (key 1) and, under `MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE`, the
lock key arrive as raw `ACTIVITY` edges. `mosaico_key_detector_t` decodes them
into click, double-click, hold and hold-release with the same
`MOSAICO_SPEC_KEY_HOLD_MS` / `MOSAICO_SPEC_KEY_DBL_WINDOW_MS` timings the
system lock key uses: feed edges through `mosaico_key_detector_activity()` and
poll `mosaico_key_detector_tick()` from `on_frame()`. Pass
`MOSAICO_KEY_DETECTOR_DISABLED` to drop the hold or the double-click window
for a product without a frame callback.

A visible product microphone can use `mosaico_rt_product_voice_toggle()` from
`on_tap()` for tap-to-talk, or pair `mosaico_rt_product_voice_press()` and
`mosaico_rt_product_voice_release()` with copied touch activity edges for
hold-to-talk. The hold operation captures the active pointer before gesture
axis classification; release therefore remains reliable after ordinary finger
drift and cannot also change page, style, brightness or volume. Products still
must not open the microphone or call board voice internals directly.

Every new screen-pointer DOWN has higher priority than an active voice turn.
The runtime immediately releases physical-key, product-microphone and wake
ownership, hides the conversation chrome and asks the board to cancel the
complete listening/processing/speaking audio session without disconnecting the
XiaoZhi transport. It also publishes READY to the product on that same input
frame, so a product-owned conversation surface disappears without waiting for
the asynchronous transport acknowledgement. A simple dismissal tap is consumed so a microphone target
cannot reopen voice on the same gesture; a classified swipe may still finish
its page or setting action. A late physical-key UP after dismissal is ignored.
The same system boundary is exposed as
`mosaico_rt_voice_cancel_for_interaction()` so another direct system-owned input
can request identical teardown without reaching into board voice internals.

For touch controllers that do not guarantee a release interrupt, enable
`CONFIG_MOSAICO_BOARD_TOUCH_POLLING`. The board then samples at 16 ms while awake
so a stale PRESSED state cannot swallow the next screen DOWN. Do not enable it
for a product that depends on touch IRQ to wake an automatically sleeping
display unless that product provides another wake source.

Set `manual_ptt_policy` to `MOSAICO_PRODUCT_MANUAL_PTT_PRESS_TO_TALK` when the
board's physical top electrodes must start on the first DOWN instead of after
the normal hold threshold. The runtime treats both electrodes as one wide
surface and stops on the first valid UP from that composite surface. This
prevents a neighbouring electrode that remains capacitively latched from
blocking later turns. It tracks physical capture ownership separately from
`mosaico_state_t.ptt`, because server status callbacks
may legitimately change that presentation flag before the finger is released.

Physical-key ownership is selected through the descriptor input tail. Keep
`MOSAICO_PRODUCT_KEY_SYSTEM_DEFAULT` for baseline home/PTT behavior, use
`MOSAICO_PRODUCT_KEY_CONTENT_EXCLUSIVE` when every visible-content chord belongs
to the product, or use `MOSAICO_PRODUCT_KEY_CONTENT_CHORD_PTT` when individual
keys are product controls but a prompt two-key hold must remain a shared manual
PTT entry. Both product-owned policies require the events capability. Under the
chord-PTT policy the product receives every raw edge and must suppress its own
short/long actions while both keys form the voice chord. Active setup, help, power
and settings surfaces retain input ownership.

System UI cues (`mosaico_ui_cue.h`) acknowledge accepted controls, capacitive
keys, explicit panel actions, volume-gesture release, wake-word
acceptance, listening begin/end, refused actions, errors, provisioning
results and charger connection. The user owns the master switch — the
`提示音/Sounds` panel toggle persists with the other settings and is also
exposed as `mosaico_rt_set_ui_sounds()`; `mosaico_state_t.sounds` reports it.
Products request the same earcons for their own controls with
`mosaico_rt_ui_cue()` from serialized callbacks instead of playing private tick
PCM. Cues never own a voice turn: they are dropped while a response is
speaking, truncated by any barge-in at the next 20 ms boundary, and mixed
additively into an open product ambient stream rather than preempting it.
Product-owned key edges are intentionally silent at the baseline so a product
can decide its own key feedback.

Navigation swipes and empty-screen taps are silent. Generated delivery PCM
uses 80% of the source cue level; the runtime still applies the user's sound
and speaker preferences.

Speaker output, UI sounds and haptics are three independent preferences.
`mosaico_state_t.vol` is the retained non-zero restore level;
`speaker_muted` determines whether the effective speaker/TTS output is zero.
`mosaico_rt_set_volume(0)` mutes, a non-zero volume unmutes, and
`mosaico_rt_set_speaker_muted(false)` restores the retained level. UI sounds do
not silence XiaoZhi. Master mute also gates the final PCM buffer to zero, so a
failed codec-volume I2C transaction cannot leak subsequent TTS or product
audio; already queued DMA may retain at most its bounded drain tail.
`haptic_feedback` gates every baseline and product haptic; disabling it also
issues an immediate best-effort motor stop. Use
`mosaico_rt_set_haptic_feedback()` rather than bypassing the central haptic
funnel.

These settings and the idle-sleep preference use the 17-byte v6 state record.
The 16-byte versions 1 through 5 are decoded and rewritten without erasing
unrelated preferences; an old zero volume migrates to muted with the default
restore level (75 on a fresh device, `MOSAICO_SPEC_VOL_DEFAULT`).
`idle_sleep_minutes` is 0 for the product default, 1/5/10/15/30 for a
user-selected timeout, or 255 for never; the control centre's Auto sleep slider
and `mosaico_rt_set_idle_sleep_option()` choose among them. An explicit timeout
also applies on external power. Older records retain the product default. Older firmware cannot
decode a v6 record, so downgrade does not preserve these settings. The
device and simulator share the same codec. Runtime setters belong to the
runtime's task: an MCP, portal or provider worker must post a bounded
copied command and wait for an owner acknowledgement instead of calling them
directly.

Navigation toasts (the mode-swipe commit 『模式 i/N · 名称』, the style-swipe
commit 『样式 i/N』 and the single-click home return) can be suppressed by
setting `policy.nav_toast_policy = MOSAICO_PRODUCT_NAV_TOAST_HIDDEN` when the
product renders its own navigation feedback or must not reveal system chrome
(disguise/boss-key surfaces). The mode dots and style ticks indicators stay,
and status/error toasts remain runtime-owned; `mosaico_rt_toast()` is untouched.

The descriptor's `power.idle_sleep_policy` sets the product's default:
`DEFAULT` follows the shared 15-minute timeout (none on external power),
`ALWAYS` also sleeps on external power, `NEVER` starts with no timeout while the
user can still choose one, and `DISABLED` hands sleep to the product, whose
Auto sleep page then says the app manages it. Its `navigation` policy gives each
mode a default style (Home, the lock key's back step and a restored state use
it) and may mark modes whose styles the product navigates itself
(`product_owned_style_mode_mask`): those keep their selected style, lose the
back step to the default and show no App appearance row in Settings; the
product selects with `mosaico_rt_navigate()` or, for Home,
`mosaico_rt_set_home_style()`. A zero-filled or older descriptor keeps style 0
everywhere. Full-bleed scenes may call `mosaico_rt_set_status_bar_transparent()`
to drop the bar's black fill, or `mosaico_rt_set_status_bar_visible(false)` to
hide the bar; control-centre detail pages still show it, and products restore
the defaults when they leave the scene.

Enable only the board services the product needs. A `NULL` clock pointer keeps
SNTP disabled and preserves the legacy firmware behavior.

MCP is an optional tail extension of the versioned board configuration. The
baseline still accepts the original ABI-v1 prefix ending at `portal`; new code
uses `MOSAICO_BOARD_CONFIG_INIT`, whose `struct_size` advertises all available
tail fields:

```c
static esp_err_t register_product_tools(struct esp_mcp_s *engine, void *ctx)
{
    /* Create tools and transfer successful registrations to engine here. */
    return product_mcp_register(engine, ctx);
}

static const mosaico_board_mcp_config_t product_mcp = {
    .register_tools = register_product_tools,
    .user_context = &product_context,
};

mosaico_board_config_t board = MOSAICO_BOARD_CONFIG_INIT(&product, product_font);
board.mcp = &product_mcp;
mosaico_board_start_ex(&board);
```

### Deterministic host board services

The simulator links `sim/mosaico_board_product_sim.c`, a thread-safe host
implementation of the public product board ABI. Cross-thread product events
are copied into a bounded queue and only delivered when the test's owner
calls `mosaico_board_sim_pump_events()`. It also provides deterministic clock,
network, motion, enhanced-audio and dual-raw-microphone feature snapshots,
in-memory product-state migration and saves, plus short-PCM and bounded-stream
observations. Tests can deterministically inject stream allocation failure,
voice-focus preemption, queue draining and underrun. Product tests may include
`sim/mosaico_board_product_sim.h` to set fixtures and inspect results;
production product code includes only `mosaico_board_product.h`.

Host `mosaico_board_start_ex()` validates and installs services for the host
tests; the runtime runs on GSP in `sim/gsp`. It does not
emulate Wi-Fi, NVS timing, codec DMA or MCP transport; those remain device
tests, while product state machines and UI reactions are deterministic on the
host.

Products with an external fuel-gauge owner publish coarse samples through
`mosaico_board_report_battery_percent()`. Any product transport that needs the
same board-owned value may call `mosaico_board_get_battery_percent()` from any
task; it returns `false` until a valid 0..100 sample has been published. This
keeps BLE Battery Service code from reaching into BSP/I2C ownership.

A product fetcher holds a realtime lease only around traffic whose latency is
user-visible. Normal cache refreshes should keep the default modem power save:

```c
mosaico_board_network_realtime_lease_t lease =
    mosaico_board_network_realtime_lease_acquire();
if (lease == MOSAICO_BOARD_NETWORK_REALTIME_LEASE_INVALID) {
    return false; /* Network is stopped or all eight bounded slots are busy. */
}

bool ok = product_run_live_stream();
bool released = mosaico_board_network_realtime_lease_release(lease);
return ok && released;
```

A product that needs a temporary high-bandwidth local data plane uses the
board-owned Session AP API instead of calling `esp_wifi_*` directly. Only one
generation can own the radio. Open is asynchronous, credentials rotate per
generation, and provisioning or shutdown may preempt it:

```c
mosaico_board_network_session_ap_t session;
ESP_ERROR_CHECK(mosaico_board_network_session_ap_open(&session));

mosaico_board_network_session_ap_snapshot_t snapshot;
do {
    ESP_ERROR_CHECK(mosaico_board_network_session_ap_snapshot(
        session, &snapshot));
    vTaskDelay(pdMS_TO_TICKS(20));
} while (snapshot.state == MOSAICO_BOARD_NETWORK_SESSION_AP_OPENING);

if (snapshot.state == MOSAICO_BOARD_NETWORK_SESSION_AP_READY) {
    product_run_authenticated_local_session(&snapshot);
}
ESP_ERROR_CHECK(mosaico_board_network_session_ap_close(session));
```

The fixed board posture is WPA2 Personal, channel 6, one client and
`192.168.4.1`; it deliberately has no captive portal. Snapshot passphrases are
valid only for the selected generation and are erased in terminal states.
`close()` is idempotent for the current closing/closed generation and restores
the station configuration through the network owner. Products still own
application authentication, TLS identity, session expiry and payload bounds.

## Resource and release rules

- Large model snapshots, decoded animation buffers and product task stacks use
  PSRAM explicitly; there is no internal-RAM fallback.
- Internal SRAM remains reserved for DMA, Wi-Fi control, audio and
  Flash-sensitive paths. A product manifest declares both estimates and hard
  budgets. Every asset file is required in the manifest and all resource values
  are positive; final ELF/Map and hardware peak measurement remain release
  evidence rather than being inferred from source file sizes.
- Avoid full-screen per-frame gradients or software alpha composition. Cache
  static backgrounds and invalidate only changed regions.
- Budget simultaneous product canvases and transition snapshots. If pages
  share a PSRAM arena, make acquisition and release explicit and verify that
  previews cannot use it concurrently. See `FIELD-NOTES.md` / Display.
- Hand-written renderers get their RGB565 primitives from the `mosaico_pixel`
  component, never from a local copy. Its ordered dither, rounding pack and
  zero-filling unpack carry three invariants that are invisible in review and
  have each shipped broken; they are guarded by a property test that calls
  the real functions (the fast test `pixel_properties`). A renderer still chooses
  per call site whether a given piece of artwork dithers or rounds — that is
  an artwork judgement no property test can derive — but it must not
  re-implement the packing to do so.
- Product host tests consume the same product descriptor as firmware
  (`sim/mosaico_board_product_sim.h`). The real GSP simulator also accepts
  `--product DIR` and compiles manifest-selected common and simulator sources.
  Use fixed clock/network/sensor fixtures, then perform hardware validation.
- Hardware gates still cover physical tearing, panel brightness, microphone
  thresholds, speaker focus and sustained Wi-Fi/voice load; RGB565 simulator
  output cannot prove those properties.

Use [Framework update](FRAMEWORK-UPDATE.md) for the upgrade procedure and
[Release policy](RELEASE-POLICY.md) for isolated committed-source builds.
`MOSAICO_IDEA_SDK_ROOT` locates a checkout and never substitutes for a release
pin. Product projects must not vendor or patch `mosaico_core`, `mosaico_board`,
`mosaico_voice`, `mosaico_wake` or `mosaico_iris`.

## Native product flow metadata

The manifest-selected simulator flow supports two metadata formats. Legacy
schema 1 requires startup, per-step and overall deadlines. Native GSP schema 2
requires `schema_version`, `fixture`, `overall_timeout_seconds` and `steps`;
the overall deadline is bounded to 0.1…120 seconds. It does not accept legacy
startup/per-step fields. The fixture keeps its own schema version 1. A product
runner must apply the fixture, enforce its declared deadline, validate every
step assertion and propagate native process failures; metadata validation does
not execute that runner or prove hardware behavior.

### Product-managed first use

Products start directly on the home screen. The compatibility call
`mosaico_rt_set_product_managed_startup(true)` remains available. It preserves
network and tutorial state. Select [optional setup pages](SETUP-COMPONENTS.md)
before including the baseline or register a presenter from `on_start`.
On the render owner, `mosaico_rt_open_wifi_setup()` returns false while
another surface has input or if the product has no Wi-Fi presenter.
Rounded-glass mode also insets the picker and keyboard, with matching input.
Connection settings provides the explicit entry for selected services.

## Shared fonts and extended product services (v8.4+)

Custom Canvas products can share the flash-mapped system `font` partition
without duplicating MMU pages or internal SRAM:

- `mosaico_gsp_font_partition_mmap()` and `mosaico_gsp_conversation_font_ttf()`
  (`components/mosaico_fonts/include/mosaico_gsp_conversation_font.h`) return
  the borrowed flash pointers already mapped by the system runtime.
- `mosaico_gfb_open()` / `mosaico_gfb_lookup()` (`mosaico_gfb_reader.h`) read
  `GFB1` packs and `GSPB` bundles with zero heap allocation.
- `mosaico_otf_cache_create()` / `mosaico_otf_cache_attach()` /
  `mosaico_otf_cache_lookup()` (`mosaico_otf_cache.h`) provide a reusable
  PSRAM-backed 4-way LRU FreeType glyph cache across up to 8 concurrent pixel
  heights with zero internal SRAM consumption.

Extended runtime, board, scheduler, XiaoZhi, and MCP product hooks are exposed
directly without build-time patches:

- Runtime & voice: `mosaico_rt_set_idle_sleep_minutes()`,
  `mosaico_rt_external_power()`, `mosaico_rt_set_language()`,
  `mosaico_rt_factory_reset()`, `mosaico_rt_voice_start_handsfree()`,
  `mosaico_rt_voice_overlay_active()`, and `mosaico_rt_voice_cancel()`.
- Scheduler & board callbacks: `mosaico_rt_scheduler_set_delivery_cb()`,
  `mosaico_board_wifi_scan_tap_set()`, and
  `mosaico_board_set_factory_reset_prepare_cb()`.
- XiaoZhi & MCP hooks: `esp_xiaozhi_chat_get_vision_session()` and
  `esp_mcp_set_page_metrics_cb()`.
- Media, zlib, JSON & compressed web assets: `mosaico_jpeg.h`
  (`components/mosaico_jpeg/`, zero-heap baseline JFIF RGB565 encoder +
  cross-platform ROM `tjpgd` / pure-C11 SOF0 decoder), `mosaico_zlib.h`
  (`components/mosaico_zlib/`, PSRAM-first allocators & zero-internal-SRAM ROM
  `miniz`/host `zlib` inflate), `mosaico_json.h` (allocation-free JSON escaping
  and key lookup), and `mosaico_embed_compressed_assets()`
  (`cmake/mosaico_web_assets.cmake` + `tools/mosaico_compress_asset.py` for
  deterministic `gzip`/`zlib-hdr` web portals).
- Timezone & IP geolocation: `mosaico_tz.h` / `mosaico_tz_net.h`
  (`components/mosaico_tz/`, 42-city catalog, 88 IANA aliases, POSIX TZ / DST
  helpers, zero-allocation 5-endpoint IP-geo parser, and PSRAM-backed async
  HTTPS auto-timezone worker).
- Shared board NAND LittleFS storage: opt-in `mosaico_nand_storage`
  (`CONFIG_MOSAICO_NAND_STORAGE_ENABLE=y`, QIO 80 MHz `SPI2_HOST`, 128 KiB
  PSRAM read cache, 8 KiB lookahead, explicit `mosaico_nand_storage_reclaim()`,
  Vibe Mode `0.5.1+` shared `/nand` contract).
- Calendar & audio DSP: `mosaico_lunar.h` (`components/mosaico_calendar/`,
  offline 1901–2099 lunar/solar-term/festival/JDN engine) and `mosaico_dsp.h`
  (`components/mosaico_dsp/`, single-precision 16 kHz FFT, A-weighted dB(A),
  32-band spectrum, 12-pitch chroma, clap onset, and YIN pitch detector).
- 2D canvas, typography & audio synthesis: `mosaico_gfx.h` / `mosaico_theme.h` /
  `mosaico_alpha4.h` (`components/mosaico_gfx/`, zero-double RGB565
  anti-aliased primitives, 480×480 design tokens, inertial scroll & fontless 2D
  widgets, 4-px aligned dirty tracking, RGB565 blend/scale/affine-xform/strip &
  A4/RLE-A4/packed-A4/bilinear-A8 blitters), `mosaico_canvas_font.h`
  (`components/mosaico_canvas_font/`, reentrant UTF-8 canvas font engine with
  baked A4/RLE-A4 faces, bilinear scaling, automatic GFB1/OTF fallback,
  ellipsization, word wrap with CJK kinsoku, and vertical CJK), and
  `mosaico_audio.h` (`components/mosaico_audio/`, 16 kHz 6-voice synth, UI SFX,
  dual-layer ambient noise, PSRAM 4–96 kHz resampling stream ring, and reentrant
  multi-slot voice recorder).
