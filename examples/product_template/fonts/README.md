# Product fonts

A product declares its own font tiers and generates its own subsets; the
framework owns the generator and the gates.

## Files

- `ui_sources.json` — which C/C++ source, header or include files hold text
  that reaches a label. The
  framework's `verify_product_ui_font_coverage.py` reads it, and **fails on
  any source under `scan_dirs` that grows Chinese string literals and
  appears in neither list**. That failure is the feature: a glyph that
  renders only because an unrelated copy string happens to include it will
  vanish the day that string is edited, and the symptom is a tofu box a
  reviewer will not connect to the edit that caused it.
- `tiers.json` — the size/role tiers this product renders with.
- `extra_chars.txt` — glyphs that no generator input mentions but the
  product still draws: index names and other identities that live in C
  string literals rather than in `content/copy.json`.

## Gates

The empty template intentionally has no generated font manifest, so do not run
these commands until the product has generated and checked in that contract.
From the product root:

```sh
FRAMEWORK_ROOT="${MOSAICO_IDEA_SDK_ROOT:-third_party/mosaico-idea-sdk}"
python3 "$FRAMEWORK_ROOT/tools/verify_product_ui_font_coverage.py" --product-root .
python3 "$FRAMEWORK_ROOT/tools/verify_product_font_manifest.py" --product-root .
```

Once a product checks in `fonts/font_manifest.json` or a glyph store file
(`fonts/glyphs/*.mgf`, which `generate_fonts.mjs --manifest` writes), both
gates run automatically through
`cmake/mosaico_product_artifacts.cmake`. Configure then requires the complete
`font_manifest.json` / `tiers.json` / `extra_chars.txt` /
`ui_sources.json` contract. Development permits input-hash drift while the
fonts are being regenerated; an isolated release does not.

## Chrome strings

Any copy the product hands across the content ABI into baseline chrome — for
example optional guide lines or a boot tagline — is drawn with **baseline**
fonts, not yours. Also declare product copy rendered with baseline tiers. List
those copy ids under `chrome_strings` in `product.json` so
`validate_product_manifest.py` holds them to the baseline charset. A glyph
missing there cannot be fixed by any product-owned font.
