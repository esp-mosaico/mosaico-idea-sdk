# ESP-Claw integration

The reference application enables `MOSAICO_WITH_ESP_CLAW` and
`MOSAICO_WITH_CLAW_WEB`. Products opt in before loading the framework
baseline. The web option follows the runtime by default. Set it to `OFF`
to keep the agent without the console, browser authorization UI and web assets.
Use independent build directories for different feature combinations.

With the option, the baseline adds:

- `components/esp_claw`: which AI service owns the product's AI entry point
  (XiaoZhi or Claw, `esp_claw_provider_*`), and the pairing that authorizes a
  browser (`esp_claw_pairing_*`);
- `components/esp_claw_runtime`: the runtime (`esp_claw_runtime_start()`), its
  data on the NAND and the management server's authorization;
- the upstream portable components in `vendor/esp_claw_runtime`
  (`vendor/README.md`), without the MCP client and server;
- `sdkconfig.claw.defaults`, after the framework's defaults and before the
  product's.

The board keeps XiaoZhi, audio, the display and the network. ESP-Claw's own
system UI, CLI, Lua hardware drivers and board audio stay off.

## Starting it

`main/main.c` shows the order a product follows:

1. `esp_claw_init()` after NVS, and `esp_claw_pairing_set_display()` with the
   board's pairing card (`mosaico_board_pairing_show()` / `_hide()`); the
   card's Cancel calls `esp_claw_pairing_cancel()`
   (`mosaico_board_set_pairing_cancel_handler()`).
2. `mosaico_board_config_t.portal` with a handler that passes requests to
   `esp_claw_portal_handle()` and `station_home = "/claw"`; and
   `ai_provider = MOSAICO_BOARD_AI_PROVIDER_CLAW` when
   `esp_claw_provider_get()` says Claw owns the AI.
3. `mosaico_board_start_ex()`, `mosaico_iris_start()`, then
   `esp_claw_runtime_start()`. Iris is available before a potentially slow NAND
   mount, so storage failure does not hide the device from diagnostics.

The runtime starts on a task of its own (32 KiB, PSRAM). It mounts the NAND,
starts the management server on port 8080 (control port 32770, five sockets)
beside the board's portal server, and starts the agent when Claw is the
provider and its data is available. Once the server listens it tells the board
(`mosaico_board_set_claw_console()`), and the control centre's connection page
offers the Claw page, which shows where to open it.

## The provider

`esp_claw_provider_set()` persists the choice (NVS namespace `esp_claw`); it
takes effect at the next boot. With XiaoZhi, the board runs the XiaoZhi voice
path and the agent stays off (the management server still runs). With Claw,
the board does not start XiaoZhi and the agent runs; the control centre shows
"Claw 模式" on the AI row and page instead of XiaoZhi's state, the boot flow does
not wait for XiaoZhi, and the AI key answers "Claw 模式下语音不可用" instead of
opening a voice turn. The WebUI's provider selector
(`components/esp_claw_runtime/web/mosaico.js`) reads and sets it through
`/api/esp-claw/provider`.

## Where it is reached

On the home network, `http://<device IP>/` redirects to `/claw` on the board's
portal server (the station page), which sends the browser to
`http://<device IP>:8080/`, the management WebUI. The control centre's Claw
page and Wi-Fi page show the address. The management server accepts a request
only when its `Host` is `<device IP>:8080` and, when an `Origin` is sent, the
matching origin, so a DNS-rebinding page is refused with 403.

## Pairing

Every management API, file and WebIM request needs a pairing token, except
`GET /api/esp-claw/provider`. That read only returns the saved and active
service (`xiaozhi` or `claw`), so the WebUI can show the current choice
before a browser is paired. `POST /api/esp-claw/provider` still needs the
token. Without a token the other routes answer 401 and the WebUI asks for
pairing.

`POST /api/esp-claw/pairing/start` shows a six-digit code full screen on the
device; `POST /api/esp-claw/pairing/confirm` with `{"code": "123456"}` returns
a 32-character token valid until reboot. The WebUI sends it as
`Authorization: Bearer <token>`, and as the `pairing_token` query parameter
where a browser cannot add a header (the WebIM WebSocket and file downloads).

A code works once, for 60 seconds, and five wrong attempts end it; the
device's Cancel ends it too. A new pairing replaces the previous token. A new
code can be asked for 10 s after the previous one at the earliest. After two
codes in a row are ended by wrong attempts, each further one locks pairing for
a minute, doubling up to an hour (429); a successful pairing ends the
sequence. The limits are in `esp_claw.h`.

The start response carries a random `session` that authorizes cancellation
of that pending request only. Send it to `POST /api/esp-claw/pairing/cancel`.
A late cancel returns 409 and cannot close a newer pairing card.

## Configuration and secrets

Settings use the `claw_app` NVS namespace. The console masks stored secrets.
The legacy `/api/config` accepts LLM and network settings. Submitting
a mask retains the corresponding key. Changing the LLM backend or base URL
requires a fresh key. IM fields are read-only through this endpoint.

### Messaging channels

- Paired browsers read `GET /api/channels`. It returns Agent state, pending
  restart, public account IDs and configured/transport state. A configured
  channel can still be inactive when XiaoZhi owns the device.
- `POST /api/channels` updates one channel. Provide `channel` and `action`.
  For `save`, Feishu and QQ require `id` and a new `secret` together. Telegram
  accepts a bot token as `secret`. `unbind` removes the stored credentials.
  Restart to replace or stop the running connection.
- Start a WeChat session with `POST /api/wechat/login/start` and `force=true`.
  Poll `GET /api/wechat/login/status` only for the returned `session_key`.
  Confirmation sends that session key with `channel=wechat` and `action=save`.
  The token stays on the device. `POST /api/wechat/login/cancel` takes the
  same session key. A new session invalidates the old one. QR work runs
  outside the HTTP server. Unconfirmed credentials expire after five minutes.
- Original strings load on older installations. After a successful change,
  the channel's complete credentials live in one versioned NVS blob. Rolling
  back to older firmware may require entering that channel again. No channel
  operation submits station credentials. Use a trusted network for the local
  HTTP console. Production devices should protect NVS and the management link.
- A failed Agent or WebIM startup leaves the console available for diagnosis,
  corrected settings and an explicit restart. The runtime still requires
  working NVS and sufficient memory to start the HTTP server.

The Wi-Fi network belongs to the board. A save that names another network, or
brings a password, goes to the board's network owner
(`mosaico_board_network_connect_request()`); if the board refuses, nothing is
saved. The Wi-Fi password is never stored in `claw_app`.

The agent's HTTP capability reaches no host until the configuration's HTTP
allowlist names one (`search_http_allowlist`, empty by default).

## Data on the NAND

The agent's memory, sessions, skills and files live under `/nand/claw` on the
board's SPI NAND (LittleFS). Before mounting, the runtime reads the first
256 KiB through the layered block device. If every byte is the erased value
`0xFF`, it logs that the superblock area is blank and lets LittleFS format it.
Any data or read failure in this area disables automatic formatting. Directory
corruption also stops the agent without formatting; recovery of such a volume
requires an explicit maintenance action. Within the application the runtime is the NAND's
only user; the Recovery uses it only while the application is not running. A
data id kept both in NVS (`claw_rt`) and next to the directory ties the data to
the configuration that wrote it: a factory reset erases NVS, so the next start
empties `/nand/claw` before the agent reads it. The management WebUI serves the
directory's files; the id file sits outside it. Without the NAND the agent
stays off and the management server still runs.

## Production

The development profile stores these secrets in unencrypted NVS and the data
on an unencrypted NAND; see `PRODUCTION-SECURITY.md`.

## Verification

- Host: `python3 tools/check_dev.py --sim --tests '^esp_claw_pairing$'` (the
  provider, pairing and its lockout, the portal routes); the panel gate's
  `*_claw*` states (`tools/gsp_panel_gate.py`).
- Build: the reference firmware with and without `MOSAICO_WITH_ESP_CLAW`, each
  in a build directory of its own, and a product template build (without it).
- Hardware: pair from a browser, read `/api/config` (every secret masked),
  change a setting and restart, switch the provider and restart, and factory
  reset (the data directory is emptied at the next start).

Blank-NAND automatic formatting still needs a hardware run with empty test NAND.
