# Font source and regeneration

The firmware ships glyph stores and GSP proxy fonts. The ESP-IDF build reads
those generated files; it does not run Node.js, fontTools, or a rasterizer.
The single outline source is:

```text
components/mosaico_fonts/source/SourceHanSansSC-Normal.otf
SHA-256: 7e5b7e586262f5e187c3397935b3a0dfbe28e08a916be0f60ec7fee2b50abd6d
```

The current system contract contains seven tiers: `emphasis_20`, `body_24`,
`unitNumber_24`, `title_36`, `dataValue_64`, `hudValue_104`, and
`wordmark_56`. They cover the system shell and its setup/content states. The
`assets.glyphChars` list in the spec also records the small set of fixed
runtime C strings that are not present in a JSON scene fragment. The old clock,
data dashboard, and ambient-page roles are not part of the contract or the
generated store.

ESP-GSP also has an optional runtime TTF/OTF fallback backed by FreeType. The
reference firmware leaves that path off because its system vocabulary is known
at build time: the current system stores are about 363 KiB, while the complete
Source Han OTF is about 16 MiB and a dynamic font file is kept entirely in RAM
(PSRAM is preferred). Product applications with genuinely unknown text may add
a measured, subsetted TTF/OTF through GSP's dynamic-font path; it is an
extension for product content, not a replacement for these deterministic
system assets.

Run these commands from the project root after changing the contract or the
UI strings that it covers:

```sh
node components/mosaico_fonts/tools/generate_manifest.mjs
node components/mosaico_fonts/tools/generate_fonts.mjs \
  --font components/mosaico_fonts/source/SourceHanSansSC-Normal.otf
python3 components/mosaico_fonts/tools/gsp_fonts.py proxies
```

`generate_manifest.mjs` collects the current GSP scene fragments and the
product template. It writes `font_manifest.json`; no retired design handoff
or browser copy is an input. `generate_fonts.mjs` writes one `MGF1` glyph
store per tier under `glyphs/`. The converter is a host-side regeneration
tool only. Do not add it to the firmware build or to the runtime image.

## Glyph store and proxy fonts

Each store file records metrics, glyph coverage, codepoints, and kerning.
`components/mosaico_fonts/tools/glyph_store.py` is the format reference.
Native icon masks live under `components/mosaico_core/assets/icons/masks/` and
are checked into the same generated asset contract.
`font_import.py` is the host-side importer used when a new rasterized store
font is intentionally added.
`gsp/proxy_manifest.json` pins every current store file and its generated
TrueType proxy by SHA-256. GSP uses the proxies while linking a scene; the
bundle substitution step then replaces proxy coverage with the committed MGF
coverage. The MGF store remains the source of truth.

Use the following checks when regenerating fonts:

```sh
python3 components/mosaico_fonts/tools/gsp_fonts.py proxies --verify
python3 components/mosaico_fonts/tools/gsp_fonts.py proxies --check
python3 components/mosaico_fonts/tools/icon_font.py proxy --check
python3 components/mosaico_fonts/tools/verify_native_ui_font_coverage.py
```

`--verify` requires the host fontTools environment. `--check` reads the
committed files and only needs the standard library. The text and icon gates
also exercise the store readers and GSP bundle substitution.

The separate conversation font is
`glyphs/font_noto_common_24_4.mgf`, generated from the pinned merged Noto
source listed in `conversation_font_manifest.json`. It is kept because the
conversation component accepts a wider multilingual character set than the
system shell.

## Product-owned font tiers

A product may declare `ui.gsp.font_proxy_manifest`, relative to its manifest.
It uses the same proxy-manifest format as the shared store. Every added name
must start with the product namespace plus `_`; its store, proxy and optional
fallback must stay inside the product directory. Shared names and proxy file
names cannot be overridden. Used sources and proxies remain hash-checked.

The scene linker emits a combined `text_fonts.json` beside the linked scene.
CMake passes that registry to glyph substitution, so custom tiers retain their
actual glyph bytes on both the native simulator and firmware. Existing products
need no new property. Product fonts count against the existing GSP font budget;
keep unknown text in the complete conversation font unless its coverage is
explicitly provided by the product.

## GSP icon font

Native icon masks live under
`components/mosaico_core/assets/icons/masks/`. `icon_font.py` turns the
manifested masks into the `mosaico_icons` GSP font so colour and opacity use
the same label path as other GSP glyphs. Regenerate it after changing a mask:

```sh
node tools/generate_native_icons.mjs
python3 components/mosaico_fonts/tools/icon_font.py proxy
python3 components/mosaico_fonts/tools/icon_font.py proxy --check
```

The icon manifest records each mask's codepoint, dimensions, and hash. The
runtime uses the generated assets; no browser design workspace is required.
