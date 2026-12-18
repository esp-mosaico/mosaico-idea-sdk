# Third-party notices

This project does not assign a license to product-owned source code. Consumers
must review the licenses of ESP-IDF, ESP-BSP, LVGL and managed components for
their distribution model.

## ESP-Mosaico BSP bundle

- Bundled source: `third_party/esp-mosaico`
- Upstream: <https://github.com/esp-mosaico/esp-mosaico-bsp>
- Canonical revision: `92216013548b15d39ee760a7fe7cd3d86a55f2f3`
- Canonical tree: `04723fdcd430727daa64be6063831654b72a633d`
- Included trees: `components/esp-mosaico-bsp` at
  `97b2022359c80d15d62b7e07e0f456e992682e6e`,
  `components/espressif__spi_nand_flash` at
  `7bf076b157a4135d842934235671b361b07a76a2`,
  `components/espressif__dhara` at
  `176a4ae799e07831e611cc5c57c8fef403eef10a`,
  `components/mosaico_nand_storage` at
  `8abf9083c7857674af2240fad0def4f4446b4f79`, and
  `components/joltwallet__littlefs` at
  `c8e582c42aa8c8b65b68beae713181bd635474e4`
- Local patch: `tools/patches/esp-mosaico-bsp-lcd-touch-public.patch` (declares
  `espressif/esp_lcd_touch` a public dependency of the BSP component)
- Licenses: Apache License 2.0 (`esp-mosaico-bsp`, `espressif__spi_nand_flash`,
  `mosaico_nand_storage`), ISC (`espressif__dhara`), and MIT / BSD-3-Clause
  (`joltwallet__littlefs` 1.23.0)

`SOURCE.json` records these revisions and the patch hash, and inventories
every redistributed blob, mode, size and SHA-256.
The root `LICENSE` is copied from the reviewed
`components/esp-mosaico-bsp/LICENSE` blob in that same inventory. The panel,
touch, fuel-gauge and codec drivers the BSP uses (`espressif/esp_lcd_co5300`,
`espressif/esp_lcd_touch_cst9220`, `espressif/bq27220`,
`espressif/esp_codec_dev`) are registry components resolved through the
dependency locks, not redistributed here.

## LVGL-derived code

- Source: historical LVGL 9.5 sources, retained as attributed test oracles
  after the LVGL runtime dependency was removed (upstream: https://github.com/lvgl/lvgl)
- Ported into:
  - `components/mosaico_core/src/port/mosaico_opa.c` (opacity rules and the
    RGB565 blend model), from `src/core/lv_refr.c`, `src/core/lv_obj_draw.c`,
    `src/misc/lv_color.c` and the RGB565 blend
  - `components/mosaico_core/src/port/mosaico_text_layout.c` (label text
    layout: line breaking, dots, alignment and glyph placement), from
    `src/misc/lv_text.c`, `src/widgets/label/lv_label.c`,
    `src/draw/lv_draw_label.c` and `src/font/lv_font.c`
  - `components/mosaico_qr` (the runtime QR images): the module map of
    `src/libs/qrcode/lv_qrcode.c`, and the RGB565 conversion LVGL displays it
    with, from `src/misc/lv_color.c` and
    `src/draw/sw/blend/lv_draw_sw_blend_to_rgb565*.c`
  - `components/mosaico_fonts/tools/font_import.py` (reading the rasteriser's
    output, used only to regenerate the glyph store), from lv_font_conv's
    output format and `src/font/fmt_txt/lv_font_fmt_txt.c`
- License: MIT, Copyright (c) 2025 LVGL Kft

Each ported module's header in `components/mosaico_core/private/` carries the
full MIT notice, and so does `components/mosaico_qr/include/mosaico_qr.h`.
Any further LVGL-derived module must carry the notice and be listed here.

`components/mosaico_qr/src/mosaico_qr_qrcodegen.c` is Project Nayuki's
QR Code generator library as LVGL 9.5 bundles it (`src/libs/qrcode/qrcodegen.c`,
the byte-mode encoder only, renamed): MIT, Copyright (c) Project Nayuki, with
its notice kept in the file.

## ESP-Iris and esp-mosaico-utils

- Component: `esp_iris`
- Source: `third_party/esp-mosaico-utils/ESP-Iris/components/esp_iris`, from
  the `esp-mosaico-utils` submodule
  (<https://github.com/esp-mosaico/esp-mosaico-utils>) at
  `6dd96954673960832a04c0d0b315a72cff4a69e6`
- License: Apache License 2.0 (`ESP-Iris/components/esp_iris/LICENSE`)

`components/mosaico_iris/idf_component.yml` resolves the component as a local
`override_path`. Its license must be preserved in source or binary
redistributions. The same submodule supplies the `mosaico.py` tooling, the
Recovery product contract, and the multi-source Vibe Mode Recovery resolver;
its `LICENSES.md` records their licensing status.

## Lucide device icons

The native A8 icons use the exact SVG paths bundled with the Mosaico V12
prototype's Lucide v1.8.0 resource. The subset, source hash, licenses and generated
asset manifest are retained in `components/mosaico_core/assets/icons/`.

- Copyright: Lucide Icons and Contributors; derived Feather icons retain
  Cole Bemis's notice.
- Licenses: ISC and MIT, as detailed in `assets/icons/LICENSE.txt`.
- Generation: `tools/generate_native_icons.mjs` uses Sharp/libvips at build time;
  firmware includes the generated masks and no new SVG rendering dependency.

## Kenney UI Audio

Eight interaction cues in `components/mosaico_core/assets/ui_cues/kenney` are
derived from Kenney UI Audio.

- Creator: Kenney Vleugels (Kenney.nl).
- Upstream: <https://www.kenney.nl/assets/ui-audio>.
- Reviewed archive SHA-256:
  `946fc23a63d535d693eb31b2eabb80c8c28d6351e2186b344ceb71b2cb1d5eb6`.
- License: Creative Commons Zero 1.0 (CC0-1.0).
- Included license and per-file provenance:
  `components/mosaico_core/assets/ui_cues/`.

The checked-in WAVs are level-matched, 16 kHz mono PCM16 derivatives prepared
for Mosaico. Normal firmware builds compile their generated PCM table and do not
download or transcode upstream media.

## Source Han Sans

The glyph store's tier fonts, `components/mosaico_fonts/glyphs/mosaico_*.mgf`
(bitmap data), are derived from `SourceHanSansSC-Normal.otf` supplied with the
design handoff. So are the
GSP proxy fonts `components/mosaico_fonts/gsp/mosaico_*.ttf`, whose rectangular
glyphs carry those fonts' boxes, advances and kerning, and the GSP font atlases
built from the same bitmaps. The proxies are Modified Versions under the OFL: they
carry the copyright notice and licence in their name table and do not use the
Reserved Font Name.

- Copyright 2014–2025 Adobe, with Reserved Font Name “Source”.
- Font source SHA-256:
  `7e5b7e586262f5e187c3397935b3a0dfbe28e08a916be0f60ec7fee2b50abd6d`.
- License: SIL Open Font License 1.1.
- Upstream license and source:
  <https://github.com/adobe-fonts/source-han-sans/blob/release/LICENSE.txt>

Distributors must preserve the applicable upstream copyright and license
notices. The reviewed OTF is kept with the font source inputs:

- `components/mosaico_fonts/source/SourceHanSansSC-Normal.otf`

It has the SHA-256 above. The complete OFL-1.1 text is included at
`third_party/licenses/SIL-OFL-1.1.txt`.

## Noto common conversation font

- Glyph store file: `components/mosaico_fonts/glyphs/font_noto_common_24_4.mgf`
  (24 px, 4 bpp, 6651 codepoints), imported from the rasterizer's CBIN, and
  the GSP font catalog built from it (the `font` partition's image).
- Source and rasterizer-output hashes: `components/mosaico_fonts/conversation_font_manifest.json`.
- Font source: merged Noto regular font from `78/xiaozhi-fonts` 1.6.0,
  revision `fa91766d7a029d4ccf153a63e7a5a1d984a742a2`.
- Rasterizer: `78/lv_font_conv`, revision
  `c420999fe79adb0bc2a480c4a64fd33fc6e34519`.
- Noto copyright: Copyright 2022 The Noto Project Authors.
- Font license: SIL Open Font License 1.1.
- Sources: <https://github.com/78/xiaozhi-fonts>,
  <https://github.com/notofonts>,
  <https://openfontlicense.org/open-font-license-official-text/>.
- Included license text: `third_party/licenses/SIL-OFL-1.1.txt`.

The store file and the catalog are used only for runtime conversational text.
They contain Noto bitmap glyph data and must retain the OFL notice when
redistributed.

## ESP XiaoZhi

- Component: `espressif/esp_xiaozhi` 0.2.0
- Source revision: `ad93efba5bdae662a7cffaff1fc113b7fa7bf393`
- License: Apache License 2.0
- Source: <https://github.com/espressif/esp-iot-solution/tree/ad93efba5bdae662a7cffaff1fc113b7fa7bf393/components/esp_xiaozhi>
- Modified: carried in `vendor/espressif__esp_xiaozhi`; every change from the
  upstream revision is in `vendor/espressif__esp_xiaozhi/mosaico.patch`
  (`vendor/README.md`).

## ESP Flash Dispatcher

- Component: `espressif/esp_flash_dispatcher` 1.0.2
- License: Apache License 2.0
- Source: <https://components.espressif.com/components/espressif/esp_flash_dispatcher/versions/1.0.2>

## MCP C SDK

- Component: `espressif/mcp-c-sdk` 2.2.0
- License: Apache License 2.0
- Source: <https://github.com/espressif/esp-iot-solution/tree/ad93efba5bdae662a7cffaff1fc113b7fa7bf393/components/mcp-c-sdk>
- Modified: carried in `vendor/espressif__mcp-c-sdk`; every change is in its
  `mosaico.patch`.

## Optional CameraBoard dependencies

`sdkconfig.camera.defaults` enables DVP capture. The component manager also
resolves USB video dependencies with the UVC video device disabled.

| Component | Version | License |
| --- | --- | --- |
| [espressif/esp_video](https://components.espressif.com/components/espressif/esp_video/versions/2.6.0) | 2.6.0 | MIT |
| [espressif/esp_cam_sensor](https://components.espressif.com/components/espressif/esp_cam_sensor/versions/2.7.0) | 2.7.0 | Apache 2.0 |
| [espressif/esp_sccb_intf](https://components.espressif.com/components/espressif/esp_sccb_intf/versions/1.0.1) | 1.0.1 | Apache 2.0 |
| [espressif/usb](https://components.espressif.com/components/espressif/usb/versions/1.6.1) | 1.6.1 | Apache 2.0 |
| [espressif/usb_host_uvc](https://components.espressif.com/components/espressif/usb_host_uvc/versions/2.6.1) | 2.6.1 | Apache 2.0 |

## ESP-MQTT

- Component: `espressif/mqtt` 1.0.0 (sources, headers, Kconfig and license)
- License: Apache License 2.0 (`vendor/espressif__mqtt/LICENSE`)
- Source: <https://components.espressif.com/components/espressif/mqtt/versions/1.0.0>
- Modified: carried in `vendor/espressif__mqtt`; every change is in its
  `mosaico.patch`.

## ESP-Claw

Built only with `MOSAICO_WITH_ESP_CLAW` (the reference firmware).

- Source: <https://github.com/espressif/esp-claw> at
  `fa8cc8b4889087b8508f082031c2af09aa5635c7` (master, 2026-08-28): the
  portable components under `components/` and
  `application/edge_agent/components/{app_config,http_server}`, without their
  test applications
- License: Apache License 2.0 (`vendor/esp_claw_runtime/LICENSE`)
- Modified: carried in `vendor/esp_claw_runtime`; every change is in its
  `mosaico.patch`, and the WebUI bundle
  `application/edge_agent/components/http_server/frontend_source/dist/index.html.gz`
  is upstream's with `tools/patch_claw_web.py` applied (`vendor/README.md`).

## Lua

Built only with `MOSAICO_WITH_ESP_CLAW` (ESP-Claw's Lua capability).

- Component: `georgik/lua` 5.5.0~7 (Lua 5.5)
- License: MIT (the Lua license), Copyright (C) 1994-2024 Lua.org, PUC-Rio;
  the notice is in `lua.h` of the managed component
- Source: <https://components.espressif.com/components/georgik/lua/versions/5.5.0~7>

## ESP Audio Codec

- Component: `espressif/esp_audio_codec` 2.6.0
- License: Espressif Modified MIT License
- Restriction: the software must be used exclusively with Espressif Systems
  products. The full license is supplied by the managed component and must be
  preserved in source or binary redistributions.
- Source: <https://components.espressif.com/components/espressif/esp_audio_codec/versions/2.6.0>
