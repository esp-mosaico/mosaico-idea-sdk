# Updating the Mosaico IDEA SDK

Products consume this repository as a pinned Git submodule at
`third_party/mosaico-idea-sdk`. The product owns its scenes, manifest,
assets and business modules; the framework owns shared CMake setup, components,
SDK defaults and validation tools.

## Development against a new framework checkout

```sh
cmake -S . -B build-framework \
  -D MOSAICO_DEVELOPMENT_EXTERNAL_SDK=ON \
  -D MOSAICO_IDEA_SDK_ROOT=/absolute/path/to/mosaico-idea-sdk
```

This mode is intentionally non-release. It lets a product exercise the new
framework without changing its reviewed submodule pin. Keep a separate build
directory for each framework checkout and profile.

## Pinning an upgrade

1. Run the product's simulator and focused contract checks on the old pin.
2. Configure with the new checkout using the development command above.
3. Review scaffold, SDK defaults, partitions, dependency lock and public API
   changes. Product-specific files stay in the product repository.
4. Update the submodule to a reviewed, clean framework commit, then run:

```sh
git -C third_party/mosaico-idea-sdk status --short
python3 third_party/mosaico-idea-sdk/tools/verify_product_baseline.py .
```

5. Reconfigure a fresh product build and record the framework commit in the
   product's migration ledger. Never copy a framework directory over product
   source files.

The product template includes only a small bootstrap CMake file. Shared
framework selection, manifest validation, baseline verification and version
checks live in `cmake/mosaico_product_setup.cmake`; future products generated
from the template therefore receive one update point instead of a copied
implementation.

## What must be checked after an upgrade

Run the product's normal simulator/host checks, then one clean ESP-IDF
application configure/build. Verify the selected product profile, generated
manifest, dependency paths, partition layout and retained Recovery contract.
Hardware acceptance is still product-specific; a successful host check does
not replace device verification.
