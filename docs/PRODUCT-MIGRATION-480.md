# Mosaico IDEA SDK 480 product migration playbook

This is the reusable migration procedure for products that consume the
Mosaico IDEA SDK baseline. It keeps product-specific screens, providers,
copy, wake words and business rules out of the shared framework.

Commands and code examples use the stable `mosaico_*`, `MOSAICO_*` and
`third_party/mosaico-idea-sdk` integration identifiers.

The physical target is a **480 x 480 square panel**. Layout, hit testing and
screenshots use the complete square device surface.

The framework's UI is ESP-GSP only. A product supplies its pages through the
GSP scene and content contract; the ownership, state, asynchronous and release
rules below apply to both the device and the host simulator.

Use this document together with:

- `docs/PRODUCT-FRAMEWORK.md` for ownership and lifecycle contracts;
- `docs/ARCHITECTURE.md` for runtime and board invariants;
- `docs/VOICE-XIAOZHI.md` for voice-session behavior;
- `examples/product_template/README.md` for build and release commands;
- the generated product's `MIGRATION.md` as its evidence ledger.

## What a migration is

A migration is not a coordinate conversion or a browser mock copied into
the UI toolkit. It is a reviewed translation of one product into the framework's native
ownership, state, input, asynchronous and release contracts.

The migration is complete only when the same product contract and declared
common sources build with the target-specific firmware and simulator
providers, the exact baseline commit is pinned and remotely obtainable, and
hardware-only behavior has separate evidence. A simulator screenshot is
useful evidence; it is not proof of touch, tearing, panel brightness/emission,
microphone, speaker, haptics, Wi-Fi or long-run memory.

## Non-negotiable ownership split

| Concern | Baseline owner | Product owner |
|---|---|---|
| System shell | Boot, onboarding, panel, HUD, sleep, global gestures, keys, navigation feedback | Product pages, content hit targets and business navigation |
| Display/input | UI owner task, 480 panel, touch sampling, gesture arbitration | Page layout and product-specific tap actions |
| Hardware state | Brightness, volume, speaker mute, haptics, network, codec, NVS services | Which controls and MCP tools expose those services |
| Product state | Versioned product-state storage service and copied events | Schema, defaults, validation, migration and transaction semantics |
| Data | Network/time snapshots and realtime leases | Providers, parsing, freshness, caching and business error states |
| Voice | Transport, wake, audio generations, follow-up gate and focus | Wake word/model opt-in, copy and product policy |
| MCP | Engine lifecycle and reconnect-safe registration hook | Tool schemas, bounded commands, confirmations and result copy |
| Fonts/assets | Generators, validators, Flash packaging and budgets | Licensed sources, tiers, text ownership and product assets |
| Tests | Simulator, strict flow runner and release gates | Fixtures, scenarios, semantic markers, goldens and hardware matrix |

Do not copy baseline components, include private headers, open board-owned
drivers, or maintain a second system shell inside a product. Extend a public
baseline service only when hardware or process-wide state genuinely has one
owner.

## Migration gates

Keep the generated product `MIGRATION.md` current. Each gate has a concrete
output; marking `PASS` without linking the evidence is not completion.

### M0 - freeze inputs and inventory behavior

Record before editing:

- product repository, delivery-package and baseline roots;
- branch, exact commit, dirty status and remote reachability;
- target, panel, touch controller, flash/PSRAM and partition table;
- every screen, mode, style, overlay, empty/loading/offline/error state;
- every transition, return path, tap target, drag, key and voice entry;
- every task, timer, queue, callback, provider and persistent schema;
- every font source/license, generated file, model and packaged asset;
- what is confirmed by source, design, simulator, logs and real hardware;
- assumptions that still require a product decision.

Do not begin by scaling coordinates. First decide which behavior is retained,
which is replaced by baseline behavior, and which is intentionally removed.

### M1 - establish the native 480 shell

The layout file must declare exactly `480 x 480`. Import design data rather
than silently clamping it:

```sh
BASELINE_ROOT="${BASELINE_ROOT:-third_party/mosaico-idea-sdk}"
python3 "$BASELINE_ROOT/tools/import_product_content.py" \
  --copy /path/to/delivery/copy.json \
  --layout /path/to/delivery/layout.json \
  --output-copy content/copy.json \
  --output-layout content/layout.json
python3 "$BASELINE_ROOT/tools/validate_product_manifest.py" product.json \
  --require-480-profile --require-versioned-sim-evidence --strict-fonts
```

If no machine-readable delivery package exists, replace the importer step
with a reviewed source-to-target map in `MIGRATION.md`; never invent delivery
JSON merely to satisfy a checkbox.

Adopt the current template CMake contract in the migration commit, including
`set(MOSAICO_PRODUCT_MIGRATION_480_GATES ON)`. That opt-in makes subsequent
firmware configure/release builds repeat the 480 and declared-font checks;
running the command above once is not a durable gate.

Mosaico layout rules:

- Design directly in the native 480 coordinate space.
- Keep all four square corners available for layout and interaction.
- Reserve baseline chrome: navigation indicators, panel affordances, voice
  modal, HUD and status/error toasts must not be covered by product content.
- Measure text with the actual font. Tables, charts, tabs and mixed-language
  labels cannot be placed from character counts.
- Use one navigation grammar for peers and one return grammar for children.
  Do not make critical actions depend on a blank-area tap or hidden gesture.
- Preview and confirm irreversible/destructive writes and user-owned
  collection replacement.
- A settled page must have an opaque stable background; a transition must be
  one continuous finger-following motion, not an exit followed by a restart.

The simulator accepts only native Mosaico coordinates:

```text
t480 X Y d|m|u    native 480 input
```

Every product flow uses `t480`; coordinates must remain within 0–479.

### M2 - move product behavior behind one owner

A normal product uses this split:

```text
main/product_content_adapter.c   content views and hit targets
main/product_board_config.c      immutable board service descriptors
src/model.c                      portable state machine and snapshots
src/device_provider.c            ESP-IDF tasks, sockets and sensors
host/mock_provider.c             deterministic simulator providers
```

Only the UI owner task mutates visible UI. A product may keep model/persistence
under that owner or declare a separate serial model owner; either way, workers
must cross the boundary with copied commands or immutable snapshots. A worker:

1. captures an immutable generation/revision and bounded input;
2. performs blocking work in private storage;
3. revalidates the generation after blocking calls;
4. publishes an immutable/latest-value snapshot with release semantics;
5. posts a copied event or coalesced invalidation;
6. never calls the UI, `mosaico_rt_*`, NVS or board hardware directly.

Choose the fence that matches the asynchronous class:

| Class | Required boundary |
|---|---|
| Latest-value provider | Lifecycle generation, immutable snapshot and stale-result rejection |
| Request/ack mutation | Request id, deadline, owner apply gate, immutable completion and timeout/cancel tombstone |
| Stream/producer | Lifecycle generation plus synchronous stop/join |

Mutable collections additionally need a revision/CAS check. A timeout by
itself is never authority to apply a late write.

Queues from different owners do not provide a global FIFO. If a product event
and a voice event can arrive in the same pump, design for either order and add
an interleaving test. Never use a stack pointer as an event payload.

### M3 - fonts, assets, memory and persistence

Font ownership follows render ownership:

- product name, mode/style labels and declared chrome strings use baseline
  chrome fonts;
- product static content may use suitable baseline tiers; generate product
  tiers when its typeface, coverage or layout differs;
- user, AI and provider-supplied dynamic text uses a deliberately broad font;
- a product font cannot repair a missing baseline-chrome glyph.

When the native-480 CMake gates are enabled and
`fonts/font_manifest.json` exists, configure runs the framework font-manifest
gate and every build reruns UI-source coverage. Keep all of these together:

```text
fonts/font_manifest.json
fonts/tiers.json
fonts/extra_chars.txt
fonts/ui_sources.json
fonts/<generated tier>.c
```

The automatic baseline check covers **declared** chrome only. Inventory every
baseline-rendered product string and route it through a copy id listed in
`chrome_strings`; a hard-coded literal omitted from that list remains a manual
review failure. Classify every C/C++ source, header or include file containing
non-ASCII string literals as rendered or not rendered with a reason.
Regenerate the manifest and every generated font C file from the reviewed
licensed font sources after copy, product metadata, tiers or UI text changes.
Updating hashes alone is not regeneration.

All assets are declared exactly once in `product.json`. Budget packaged Flash
and the maximum simultaneous decoded workspace separately. Keep large
snapshots, decoded frames and eligible stacks in PSRAM, but reserve internal
RAM for DMA, Wi-Fi, audio and Flash-sensitive paths. A declared PSRAM budget is
not a measured high-water mark.

System preferences and product data use separate versioned storage domains.
Use fixed byte order, a magic/version and explicit migration. Never erase NVS
automatically after an initialization error. Speaker mute is a logical state,
not merely volume zero; retain a restore volume and distinguish desired state
from physical driver convergence.

### M4 - data, voice and MCP

#### Product data

Product providers depend on product/network lifecycle, not on XiaoZhi being
READY. Latency-sensitive live streams and urgent user delivery hold a realtime
network lease and release it exactly once; ordinary background refresh keeps
the baseline power policy. Use HTTPS with the platform trust bundle. A
blocking HTTP result is committed only after generation/revision revalidation.

Every data surface has explicit loading, stale, empty, partial and error
states. Market or sensor values should include source and observation time
when those affect user interpretation.

#### Continuous voice

Use the active state machine in [XiaoZhi integration](VOICE-XIAOZHI.md).
Wake-originated conversations use one bounded REALTIME generation with guarded
PCM admission; physical PTT uses a discrete MANUAL turn. Preserve session and
generation fencing when connecting product UI to these shared states. Validate
wake, echo/noise handling, follow-up admission and cancellation on hardware.

#### MCP

Registration, discovery and execution are different evidence:

- `registered` or `attached` proves only local engine ownership;
- cloud discovery requires initialize, tools/list and a response on the wire;
- a tool is usable only after a real tools/call and owner completion.

Register the complete tool surface before starting chat transport. Treat
sessionless initialize/list as transport-scoped control traffic; keep a
state-changing tools/call bound to the current audio generation. Keep the
legacy discovery shape compact (`name`, `description`, `inputSchema`) and
measure the catalog against the selected transport's reviewed budget. `4096`
bytes is a conservative current-product example, not a framework constant;
larger catalogs require proven end-to-end pagination. Structured call results
may still include `isError` and result fields.

MCP callbacks run outside the UI/product owner. They validate and copy a
bounded command, post it to the owner, then wait for an immutable completion.
They never touch the UI, hardware, providers, product state or persistence.
Irreversible writes and user-owned collection replacement use preview and a
later user turn for confirmation; a model must not preview and commit in the
same turn. Idempotent settings such as brightness, volume and mute apply
immediately through the owner and return read-back state. Fixed-capacity
collections never silently evict an item: require an explicit replacement
identity.

Do not log raw MCP/MQTT payloads, topics, URLs, tokens or transcripts. Log
method, scope, byte count, generation, request identity and bounded numeric
state only.

### M5 - deterministic simulator evidence

Keep fixtures and flows versioned (`name.vN.json`). Once reviewed, create the
next version instead of changing the meaning of the existing file. A flow has
at most 64 steps, a bounded overall timeout and at least one log or screenshot
assertion for every step. `pre_delay_seconds` is bounded to 0.1..5 seconds and
is useful only to wait for an explicitly known UI settlement; prefer a state
marker when one exists.

Minimum visual/state matrix:

- Chinese and English;
- every mode/style and navigation/return path;
- loading, empty, partial, stale, offline and error;
- modal preview, confirm, cancel and timeout;
- short, three-line and over-capacity dynamic text;
- voice listening, processing, speaking, follow-up, error and exit;
- font-failure fallback where external fonts are used.

Screenshots must be complete 480 x 480 RGB565-faithful captures. A visual PASS
does not replace semantic state markers. Keep the short release smoke flow
separate from long exploratory/product-design audits.

### M6 - hardware and release

Run hardware evidence separately from simulator evidence:

- query the live ESP-Iris Device ID, Boot ID, partition and health before work;
- use Gateway recovery-mode OTA (`mosaico.py iris app-update`) for app-only
  changes;
- use a System Update (`mosaico.py iris system-update`) after partition-table,
  model, font or asset changes, and `tools/migrate_to_utils_recovery.py` for a
  board not yet on the framework's layout;
- test touch edges, every swipe/return, sleep, panel, keys and haptics;
- verify tap feedback once and no drag/swipe vibration;
- verify brightness, volume, mute and haptics through UI and MCP;
- test near/far wake, background speech, echo, barge-in, three follow-up turns,
  silence exit and disconnect/reconnect;
- prove cloud initialize/list/call, not only local MCP attachment;
- test provider start/stop, rapid navigation and offline recovery;
- record heap, largest block, PSRAM, queue drops, watchdogs and task stacks in
  the product's declared acceptance run. Select additional stress duration and
  scenarios for the changed behavior or failure being investigated.

Use [Recovery workflow](recovery-first-workflow.md) for device commands and
acceptance. Use [Release policy](RELEASE-POLICY.md) and the product release
skill for source provenance and delivery order. Keep sizes, hashes and device
results with the retained release artifacts; make the pinned baseline commit
obtainable from the product's configured remote.

## Definition of done

A migration may be handed off only when every applicable item is true and each
non-applicable capability has a rationale:

- the ownership map has no product access to baseline private state;
- layout/copy import and manifest validation pass at native 480;
- every source and asset intended for delivery is declared and compiled;
- product font and baseline chrome coverage pass;
- product-state migration is tested from every supported schema;
- worker stop/cancel/timeout/late-result interleavings are tested;
- versioned simulator flows cover the declared state matrix;
- a fresh firmware build passes Flash, internal RAM, PSRAM and asset budgets;
- hardware evidence names what was actually tested and what remains;
- baseline and product histories are versioned separately;
- the exact baseline gitlink is clean, reviewed and remotely reachable;
- release artifacts are tied to clean commits by size and hash in an immutable
  external release record.

## Anti-patterns caught during the first 480 migration

- Scaling every constant by 4/3 instead of re-laying out the expression.
- Treating a square panel as a larger round panel.
- Copying baseline HUD, back controls or page indicators into product views.
- Using a product font to hide a baseline-chrome glyph defect.
- Rendering user/provider/AI text with a narrow static subset.
- Flashing only the app after a model/font/asset change.
- Keeping a dialog visible and calling that continuous conversation.
- Reusing an old audio generation or opening upload before the TTS tail drains.
- Calling local MCP attachment cloud registration success.
- Letting an MCP/HTTP worker mutate the UI, NVS, hardware or the product model.
- Returning timeout without a tombstone, then applying the late event.
- Assuming voice and product queues have one global order.
- Making a destructive voice write preview and commit in the same user turn.
- Silently evicting an item from a fixed-capacity collection.
- Gating product networking on voice readiness.
- Implementing mute only as a codec volume write.
- Vibrating throughout a drag or from a programmatic action.
- Logging raw payloads, signed URLs, topics, tokens or transcripts.
- Using an XRGB8888 screenshot as proof of RGB565 output.
- Editing an approved flow in place instead of creating its next version.
- Treating simulator PASS as microphone, motor, touch, panel or soak evidence.
- Releasing from an external path, dirty worktree or unreachable gitlink.
- Treating a declared PSRAM budget as measured runtime headroom.
