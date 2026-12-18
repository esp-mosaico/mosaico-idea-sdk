# The system UI on ESP-GSP

The framework links the system scene from `components/mosaico_core/ui/`.
ABI 3 products contribute Home fragments and portable callbacks. ESP-IDF and
the simulator use the same scene pipeline and glyph store. Component and
host-tool versions come from `components/mosaico_core/idf_component.yml`
and `tools/gsp_tools.lock.json`.

## Ownership

Scene JSON owns layout, styles, static assets, and native gestures and actions.
The generated C API exposes typed setters, events and template descriptors.
The shared runtime owns persistent and product-facing state. Product workers
request work through the runtime's callback and mailbox contracts
([product architecture](PRODUCT-FRAMEWORK.md)).

Use native PageFlow, Drawer and input widgets. C selects state through
generated helpers and observes native outcomes. Use runtime images for
occasional pixels and Canvas for continuously produced sources such as video.

| Surface | GSP implementation | Runtime owner |
| --- | --- | --- |
| Home and mode pages | Horizontal PageFlow over the product roots | Commits the mode after native settle |
| Status bar and page dots | Shared chrome above the page roots | Updates clock, indicators and selected page |
| Control centre | Top-edge Drawer and full-screen detail layers | Commits page routing and persisted controls |
| Voice and transcript | Layer and conversation-font paragraphs | Owns turn state, visibility and input |
| Optional Wi-Fi setup, help and activation | Localized overlays | Routes explicit requests and returns input on dismissal |
| Toast, wake guard and HUD | Layers, native opacity and progress | Supplies values and visibility deadlines |
| Edge swipes and physical keys | Runtime pointer observer and key queue | Applies brightness, volume and Home navigation |

## Overlay and input ownership

A detail layer covers the drawer before C hides or changes the surface under
it. Hidden drawer/page-flow controls can still interfere with input in some
configurations. The stage tracks independent owners for panel detail,
Wi-Fi setup, help, voice, activation and pairing. While an owner covers Home, the stage
disables native page-flow input and restores a previous in-flight settle
without committing product navigation. The contact remains covered through
release.

ABI 3 suppresses native product controls while a system overlay owns input
and checks ownership again before delivering a callback. Dynamic Settings
hit regions are enabled only for the active page. A child explicitly shown
under a hidden ancestor can otherwise retain a native hit target.

The UI seam in `components/mosaico_core/private/mosaico_ui.h` translates
runtime state into typed scene calls. The GSP callbacks report page-flow and
drawer outcomes through `runtime_ui_event()`; C leaves their drag and settle
animations to GSP. Use app timers for state deadlines and native animation
helpers for visual transitions.

## Efficiency

- Name objects that the application changes. Unnamed static objects can use
  compiler dead-object removal, culling and rectangle merging.
- Keep moving roots small. Each reachable index cell lists the root's
  commands. Manifest `cmds/tile` measures traversal work; the actual renderer
  span capacity is checked separately along with font packs and product size.
- Use one label or value widget per unit of data, and opaque fills for
  opaque surfaces. Use native snapshots during GSP transitions.
- Keep static bake disabled so static text uses the same substituted
  glyph-store glyphs as runtime text. See the
  [font build contract](../components/mosaico_fonts/FONT-SOURCE.md).

## Verification

The [native regression gates](../parity/README.md) use the current GSP
baselines. Check settled frames separately from repeating animation. The
[development guide](DEVELOPMENT.md#the-gsp-ui) describes the native runtime
flow and how to compare the board and simulator.
