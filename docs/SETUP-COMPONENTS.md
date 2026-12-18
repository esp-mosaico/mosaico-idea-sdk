# Product startup and optional setup pages in 8.3

The runtime starts the product after display and state restoration. It never
waits for a network, an AI account or completion of a tutorial. The board
initializes the network and clock after the render owner reports ready and
loads enabled local rules before starting voice. Network requests from
`on_start` may report unavailable. Retry on a later network event.
Product ABI 3 and the board configuration ABI are unchanged.

## Build selection

Set options before including `cmake/mosaico_baseline.cmake`. The framework
root is the full reference application. New products start without these
pages. Give each profile its own build directory and sdkconfig.

| CMake option | Product default | Resource or service |
| --- | --- | --- |
| `MOSAICO_WITH_WIFI_SETUP_UI` | OFF | Network list, shared keyboard, SoftAP QR, portal and setup prompts |
| `MOSAICO_WITH_XIAOZHI_SETUP_UI` | OFF | Activation scene, code, QR and voice cue |
| `MOSAICO_WITH_ONBOARDING_UI` | OFF | Help in Settings and five optional practice pages |
| `MOSAICO_WITH_ESP_CLAW` | OFF | Agent, channel services and persistent configuration |
| `MOSAICO_WITH_CLAW_WEB` | Follows ESP-Claw | Console, device authorization and pairing card |

The UI modules in `components/mosaico_core/optional` compile in the core
target to share the private render owner and generated GSP types. The same
feature list controls scene linking, board assets and PC runtime builds.
The web server also requires the optional Claw runtime. See
[Claw management](ESP-CLAW-INTEGRATION.md) for pairing and credential changes.

Use `CONFIG_MOSAICO_XIAOZHI_ENABLE`, `CONFIG_MOSAICO_WAKE_WORD_ENABLE`
and `CONFIG_MOSAICO_AUTOMATIONS` for the independent service choices.
The root `sdkconfig.offline.defaults` overlay turns these three off while
retaining Wi-Fi services, the display and local product controls.
With only Claw compiled, Claw runs without rewriting the stored preference.
When both providers are present, changing the provider takes effect on restart.

### Existing products

A product such as `layer-watch` that expects the built-in Wi-Fi picker should
set the following option before including the baseline.

```cmake
set(MOSAICO_WITH_WIFI_SETUP_UI ON CACHE BOOL "Include Wi-Fi setup")
```

On the render owner, query `mosaico_rt_setup_available(page)` and open a
page using `mosaico_rt_setup_open(page)`. The existing
`mosaico_rt_open_wifi_setup()` remains supported. A missing page or busy
display returns false. Pairing starts only from the authorized pairing
protocol. The corresponding capability can be queried but cannot be
opened with an arbitrary code through this dispatcher.

To own the screen, register a product callback from `on_start`. The callback
returns true only when it has accepted the request. A product page must
enter and leave its own modal state with `mosaico_rt_set_product_modal`.
Unregister using a null callback before disposing of its context.

```c
#include "mosaico_runtime.h"

extern bool product_network_show(void *context);

static bool open_network(mosaico_setup_page_t page, void *context)
{
    if (page != MOSAICO_SETUP_WIFI || !context) return false;
    return product_network_show(context);
}

void product_setup_start(void *context)
{
    mosaico_rt_setup_register(MOSAICO_SETUP_WIFI, open_network, context);
}
```

The shared network picker returns to the product after success. Back from
a password returns to the list. Back from a panel-launched picker restores
the panel. Use Connection to activate XiaoZhi. Leaving the activation page
disarms it until the next explicit request. Asynchronous network and voice
events can refresh state without raising a page.

## Checks

Run the scene scripts against the full and trimmed PC builds. Script checks
run in the driver. `--no-check` disables assertions specific to the separate
default evidence script.

```sh
python3 tools/gsp_runtime_run.py --build-dir /tmp/gsp-full --script sim/gsp/runtime_setup.script --no-check
cmake -S sim/gsp -B /tmp/gsp-trim -DMOSAICO_WITH_WIFI_SETUP_UI=OFF -DMOSAICO_WITH_XIAOZHI_SETUP_UI=OFF -DMOSAICO_WITH_ONBOARDING_UI=OFF -DMOSAICO_WITH_CLAW_WEB=OFF
python3 tools/gsp_runtime_run.py --build-dir /tmp/gsp-trim --script sim/gsp/runtime_minimal.script --no-check
python3 tools/test_provisioning_portal_browser.py --output /tmp/mosaico-portal
python3 tools/test_claw_channels_browser.py
```

Browser tests require Playwright with Chromium. They intercept requests and
never contact messaging services. The host channel test covers credential
validation, session matching, failed writes and restoring a tombstone.

On the designated board, measure `boot_ms` and `display_to_product_ms`
over at least 20 cold starts. The log reports runtime readiness, including
product `on_start`. Verify first visible pixels separately. Collect internal
heap minimum, largest block, PSRAM and task counts while idle and during
network and voice activity. Repeat incorrect password, storage failure,
cancel, reconnect, activation expiry, three-turn voice, real WeChat scan and
Feishu reconnect after a reboot. Confirm unlink after a second reboot.
