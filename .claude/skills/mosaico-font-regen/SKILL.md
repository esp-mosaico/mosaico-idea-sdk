---
name: mosaico-font-regen
description: Regenerate and verify a Mosaico product font manifest and glyph store files after changes to hashed inputs, copy, tiers or font files. Use for font hash drift and product typography updates.
---

# Regenerate product fonts

Resolve the framework and product roots. If the product declares a font
manifest, read its source paths, SHA-256 hashes, roles and tier inputs. Use the
product's declared fonts; a matching filename does not establish source identity.
Products without a font manifest need this workflow when adding product fonts.

From the product root, generate the manifest with its declared inputs:

```sh
node <fw>/tools/generate_product_font_manifest.mjs \
  --product product.json --copy content/copy.json \
  --extra fonts/extra_chars.txt --tiers fonts/tiers.json \
  --font-source <role>=<font-path> --out fonts/font_manifest.json
```

Repeat `--font-source` for each role. Single-font manifests use `--font <path>`.
Use absolute paths or `$HOME`; shell expansion does not expand `role=~/path`.

- For a version-only input change, expect the recorded input hash to change
  while the charset, tiers and glyph data remain unchanged. Investigate
  unexpected differences against the declared inputs.
- For copy, typography, source-font or tier changes, regenerate the affected
  glyph store files (`fonts/glyphs/*.mgf`) with
  `<fw>/components/mosaico_fonts/tools/generate_fonts.mjs --manifest`
  using the commands in the product's `fonts/README.md`. Review changed glyphs
  and layout. These differences are part of the requested font change.

Verify the generated result:

```sh
MOSAICO_IDEA_SDK_ROOT=<fw> python3 <fw>/tools/verify_product_font_manifest.py \
  --product-root . --release-gate
```

This validates font inputs and output; publishing follows the release procedure.
