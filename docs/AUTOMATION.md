# XiaoZhi local automation rules

The standard firmware exposes two MCP tools when the local store is ready.
`CONFIG_MOSAICO_AUTOMATIONS` defaults to `y`. A new installation starts empty.
The user adds one rule at a time, and a successful addition is enabled immediately.
Rules run locally while the application and its GSP pump are running. A voice
command still needs XiaoZhi connectivity. There is no dependency on an IFTTT
account, a web hook, or a cloud scheduler.

## Try it

| Say to XiaoZhi | Tool | Arguments |
|---|---|---|
| 每天晚上十点把屏幕亮度调到百分之二十，添加一条自动化规则 | `self.automation.add` | `{"when":"at=22:00","then":"brightness=20"}` |
| 再加一条联动，电量降到百分之二十时震动一下 | `self.automation.add` | `{"when":"battery_le=20","then":"vibrate"}` |
| 每次倒计时结束时，屏幕上显示休息一下 | `self.automation.add` | `{"when":"timer_done","then":"toast=休息一下"}` |
| 查一下我有哪些联动规则 | `self.automation.manage` | `{"op":"list"}` |
| 第一条联动运行过几次 | `self.automation.manage` | `{"op":"get","id":1}` |
| 暂停第一条联动 | `self.automation.manage` | `{"op":"pause","id":1}` |
| 重新启用第一条联动 | `self.automation.manage` | `{"op":"resume","id":1}` |
| 删除第一条联动 | `self.automation.manage` | `{"op":"delete","id":1}` |
| 这台设备支持哪些自动化条件和动作 | `self.automation.manage` | `{"op":"catalog"}` |

IDs are stable positive integers. Use the ID from a tool reply. An ordinal
in a conversation may refer to a different ID after a deletion. Ask for the
list when ambiguous. If the user requests several actions, create one rule per
action. Rules are independent and do not form a transaction. One-shot alarms
and countdowns continue to use the [scheduler](VOICE-XIAOZHI.md).

## Discovery and paging

Keep the advertised surface stable across rule edits. `tools/list` carries the
two schemas and short hints. `manage` loads the detailed vocabulary and the
user's rules on demand. New product capabilities use the same two tools.
No list-change notification or server cache refresh is required after an edit.

1. Use `{"op":"catalog"}` to get the base vocabulary. For extra products,
   pass the returned nonzero `next` as `id` with the same operation. Extension
   entries provide the key, a display label and integer limits. Use event keys
   directly and format actions as `key=value`.
2. Use `{"op":"list"}` for up to four definitions. Repeat with
   `{"op":"list","id":4}` if the reply has `"next":4`. End at `next=0`.
   The list cursor is the last listed rule ID. Deleting an earlier rule
   does not shift subsequent IDs. Each call sees the current committed state.
3. Use `get` with one ID to inspect `enabled`, `available`, `runs` and `last_ok`.
   A missing product hook leaves the saved rule dormant. Counters reset on
   reboot. `last_ok` is null until the first run. Success for an asynchronous
   action means the product accepted the command. Confirm physical effects
   using product telemetry where needed.
4. Use `pause`, `resume` or `delete` with one ID. There is no delete-all
   operation. Adding an exact duplicate returns the existing ID, including
   when paused. Resume explicitly. At capacity, delete an unwanted rule
   before adding another.

### Measured discovery sizes

Run `python3 tools/test_xiaozhi_wire.py` with managed cJSON available. The host
fixture uses the real vendored encoders and registration code, project
`esp_mosaico` version `8.2.0` and numeric JSON-RPC ID 1. Counts are UTF-8 bytes
in one JSON-RPC reply before the transport envelope, excluding the terminating
NUL. Project names, versions, request IDs and optional products can change
the lengths.

| Registered tools | Legacy | 2026-07-28 |
|---|---:|---:|
| 9 scheduler + 3 device | 2,588 | 2,737 |
| Above + 2 automation (default) | 3,282 | 3,431 |
| Above + 2 camera | 3,694 | 3,843 |
| Above + Firecrawl | 3,902 | 4,051 |

The XiaoZhi compatibility encoder bounds each page to
`min(CONFIG_MCP_TOOLLIST_MAX_SIZE, 8000)`. The 4 KiB reference-profile regression
budget is a local design choice. Neither number guarantees an external service
limit. Independent custom MCP tools still use the protocol's opaque
`nextCursor`. Rules and extensions use an integer `next` inside the result.
The test also forces a 1,800-byte page limit, checks both protocols for
duplicate or missing tools and fills all 32 slots. The 16-tool list is
unchanged when full. The fixture with 48-byte toast values requires eight
rule pages. Its largest JSON-RPC page is 906 bytes. The engine reserves
896 bytes for the inner text, with earlier pagination if necessary.

## Vocabulary and timing

| `when` | Behaviour |
|---|---|
| `at=HH:MM` | Daily local time, after time sync. No catch-up on restart or first clock sample. At most once per date during one boot. |
| `every=N` | Every 10–86,400 seconds while running. Starts on first poll after add, resume or boot. Missed periods coalesce. |
| `battery_le=N`, `battery_ge=N` | Cross to ≤ or ≥ a percentage from 0 to 100. Re-arm two percentage points beyond the threshold where possible. |
| `power_on`, `power_off` | Enter or leave the board's external-power state, derived from active USB or charging. |
| `charge_start`, `charge_stop` | The battery monitor detects a charging state change. |
| `wifi_on`, `wifi_off` | The board network owner reports an online state change. |
| `timer_done` | The framework's system countdown completes. Cancellation does not match. |
| `shake` | A shake event from the board IMU or product. |

State conditions record their initial value without firing. A product that
posts existing sense events can also use `tilt`, `knock`, `clap`, `blow` and
`pickup`. The reference catalog omits those events because the stock driver
only detects shakes.

| `then` | Behaviour |
|---|---|
| `brightness=10..100`, `volume=0..100` | Set a percentage through the runtime settings interface. |
| `mute=0\|1`, `sounds=0\|1`, `haptic=0\|1` | Toggle speaker mute, UI sounds or haptic feedback. |
| `vibrate` | Request one click. Respects the haptic preference. |
| `toast=文字` | Show a short message. Up to 48 UTF-8 bytes. Quotes, backslashes, control characters and malformed UTF-8 are rejected. |

Use decimal integers without leading zeros, except for the two-digit clock
fields. The interpreter only accepts the defined commands and the product's
explicit callbacks. It never evaluates supplied code or dispatches arbitrary
MCP names, camera operations, HTTP requests or shell commands. Avoid rules
that repeatedly change the same setting in opposite directions. Matching
actions execute individually in round-robin order. There is no priority or
conflict resolver.

## Product example

Add [product_automation.c](../examples/product_mcp/product_automation.c) to
your product's sources. Include [product_automation.h](../examples/product_mcp/product_automation.h).
Call `product_automation_init(queue_lamp, context)` before
`mosaico_board_start_ex()` and check the result. The product supplies a
nonblocking `bool queue_lamp(uint16_t percent, void *context)`. From an
event task, call `product_door_opened()` when the door opens. An example
rule is `{"when":"desk.open","then":"desk.lamp=60"}`. The host test drives
this path through a simulated door and lamp. A physical lamp needs its own
driver or hub.

For a custom device, bind one static table of up to 16 named hooks using
[mosaico_board_automation_bind](../components/mosaico_board/include/mosaico_board_automation.h).
A null `apply` declares an event. The other entries declare integer actions
with inclusive limits in 0–65,535. Choose stable, unique product-qualified
keys up to 23 bytes using lowercase ASCII, digits, underscores and dots.
Keep labels within 48 UTF-8 bytes. Keep the table and context alive throughout
the application. A reboot resolves saved keys by name even when table order
changes. Do not reuse a retired key for a different action. Product ABI 3
is unchanged.

## Storage and execution

- The engine keeps up to 32 definitions. Each uses 84 bytes plus a shared
  16-byte header with version, checksum and high-water ID. The maximum NVS
  payload is 2,704 bytes before NVS metadata and any free space for rewrites.
  It shares the `mosaico` namespace under `rules`. Factory reset clears it.
  Keep sensitive information out of rule text.
- The existing store worker commits an immutable candidate. The active table
  switches after success. A failed write leaves the previous active table in
  use. A two-second timeout can leave a write in progress. Query before
  retrying. A corrupt or incompatible blob disables the engine and both
  tools, preserving the data for recovery.
- State and the candidate table live in PSRAM. Parsing happens on changes
  and restore. The GSP pump checks rules at most every 125 ms, samples only
  needed inputs and runs at most one action per poll. A rule has a two-second
  cooldown. Repeated signals before a poll coalesce. No extra task or network
  round trip is needed to fire a rule. Delivery is best effort, including
  during sleep, heavy load and storage operations.
- For hardware validation, add a harmless periodic toast, query its ID and
  run count, pause it and reboot. Confirm the paused state survives. Resume,
  disconnect the network and check local execution. Reconnect, query the
  count, delete that ID and verify the list again. Check heap, stack and frame
  telemetry while running a normal voice session.
