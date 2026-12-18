# Native GSP icons

`lucide-paths.json` pins the paths used by the reviewed native icon source
(Lucide v1.8.0), including its upstream source SHA-256. `LICENSE.txt` retains
the Lucide ISC and Feather-derived MIT notices. See `THIRD_PARTY_NOTICES.md`.

`tools/generate_native_icons.mjs` renders each SVG at its actual device size
and stroke width. It writes one A8 coverage mask per icon into `masks/`, a
binary PGM (8-bit coverage, rows not padded; the glyph store's format,
`components/mosaico_fonts/tools/glyph_store.py`). The manifest records renderer
versions, native dimensions, strides and the SHA-256 of each mask's rows padded
to four bytes. There is no post-raster resizing.

With Node and Sharp available in the development environment:

```sh
node tools/generate_native_icons.mjs
node tools/generate_native_icons.mjs --verify
```

Run from the framework root. Set `NODE_PATH` if Sharp is installed outside the
project. Generated files are checked in; ordinary simulator and ESP-IDF builds
do not require Node, Sharp or an SVG renderer. To reproduce exact bytes, use
the Sharp/libvips/librsvg versions recorded in `manifest.json`.

GSP draws these masks as glyphs of the icon font `mosaico_icons`
(`components/mosaico_fonts/gsp/icons/`, see "GSP icon font" in
`components/mosaico_fonts/FONT-SOURCE.md`). After regenerating the masks, run
`python3 components/mosaico_fonts/tools/icon_font.py proxy` and commit its
proxy and `icon_manifest.json`. A new mask also needs a line in
`sim/test_icon_fade.c`'s list of icons, which `gsp_icon_tools` checks.
The masks are GSP build inputs ("The glyph store" in `FONT-SOURCE.md`).

The icon font draws the masks at 1:1 scale in the scene's colours. Wi-Fi,
robot, sound and bell states use their actual disconnected or muted paths.
Battery fill remains dynamic. Widget hit areas and runtime actions remain
independent of the visible icon bounds. New display sizes need their own
generated masks and glyphs in the icon font.

The status bar uses the 32 px battery mask so its outline has the same optical
weight as the 26 px Wi-Fi and robot masks. The existing 28 px battery remains
available. Each size has its own interior gauge geometry; zero draws no fill
and an unavailable reading draws a dash. Connecting status animates only the
mask opacity, and covered/settled status stops the animation.

An original filled 16 px power bolt is pinned in the generator's `shellPaths`
and recorded separately from Lucide in the manifest. It adds 256 mask bytes.
On a reported external-power connection, chrome shows the badge beside the
battery and colors both green; the interior still reports the actual level or
unknown dash. This avoids hiding the gauge beneath a lightning overlay. The
badge is static, shares status-bar coverage, and updates on plug/unplug even
without a changed percentage. It denotes the runtime's reported power state,
not an independently verified charger/full-charge flag.

Verify native 480×480 screenshots at 100% zoom. Larger nearest-neighbor crops
are useful for inspecting coverage, but are not evidence of device sharpness.
Check transparent backgrounds, active/offline states, list alignment, R60
clearance, and pause/resume before the ESP32-S31 build. OLED appearance and
animation performance still require hardware validation.
