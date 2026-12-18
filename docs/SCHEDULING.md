# System timers and reminders

The runtime owns countdowns, calendar reminders and due notifications. Standard
products get the background tick, device-wide NVS storage and XiaoZhi tools
automatically. Product MCP hooks are optional. No Pillowstar source is needed.

Include `mosaico_scheduler.h` (also included by `mosaico_runtime.h`). Call owner
APIs from serialized product callbacks:

```c
/* One system countdown, independent of network time. */
mosaico_rt_timer_start(15000, "闭眼休息一下");
mosaico_rt_timer_pause();
mosaico_rt_timer_resume();
mosaico_rt_timer_stop();

/* Up to six independent reminders; relative or local calendar time. */
mosaico_reminder_spec_t reminder = {
    .delay_seconds = 30,
    .text = "喝水",
};
uint32_t id;
const char *error = mosaico_rt_reminder_add(&reminder, &id);
if (error) mosaico_rt_toast(error);
```

The runtime handles expiry without an application timer or `on_tick` hook.
`mosaico_rt_scheduler_snapshot()` is a non-blocking, thread-safe copy for UI
bindings and diagnostics; retry if a publication briefly owns the snapshot.
Worker tasks use `mosaico_rt_schedule_submit/poll/abandon`. Requests are copied,
have a 750 ms apply window, and never apply after cancellation wins. Once apply
starts its outcome must be queried. Schedule batches commit all entries or none.

`mosaico_countdown.h` also provides a portable monotonic model for product
actions, such as stopping ambient playback. Pillowstar's sleep timer uses this
model; its scene/sleep policy stays in the product.

## Default XiaoZhi tools

`CONFIG_MOSAICO_SYSTEM_SCHEDULER=y` is the default. Every new MCP engine gets:

| Tool | Purpose |
| --- | --- |
| `self.reminder.schedule` | One saved reminder, alarm or deferred connected-tool instruction |
| `self.reminder.list` | Device local time, task IDs/status and system countdown |
| `self.reminder.cancel` | Cancel one ID; ID 0 requires an explicit cancel-all request |
| `self.reminder.get_due` | Current due content; no historical replay |
| `self.timer.start` | Start/replace the single system countdown, in seconds |
| `self.timer.pause`, `self.timer.resume`, `self.timer.cancel`, `self.timer.status` | Control/query the countdown |

One utterance can create several independent reminders through consecutive
`schedule` calls. Their full text is stored separately. `text` is limited to
120 UTF-8 bytes per task; relative delays to seven days. `at` accepts local
`HH:MM` (next occurrence) or `YYYY-MM-DD HH:MM`; `daily` requires `HH:MM`.
Calendar/voice reminders require a synchronized clock for durable deadlines.
Relative reminders then use monotonic time and reconstruct after reboot.
Countdowns can run offline; a running countdown restored without a wall-clock
deadline resumes paused. A saved wall deadline reconstructs after clock sync.

At expiry the framework sends the short event `播报到点提醒` or `执行到点任务`.
XiaoZhi fetches `get_due`, speaks naturally, or uses its connected tools when
`execute=true`. MQTT/UDP is primed with encoded silence; microphone PCM is not
sent for this notification. Accepted commands are never automatically resent.
Submission confirms admission, not successful external execution.

Notifications dismiss after speech/error, yield to explicit user takeover,
and have a 45-second watchdog. Setup/settings and active voice ownership defer
admission. Pending reminders older than five minutes become missed; daily ones
advance. Without a voice backend, non-executing reminders/countdowns use the
system toast and haptic. External instructions never pretend to execute offline.
An idle post-reply follow-up yields on a fresh quiet AFE frame at a deadline;
an ongoing speech candidate/capture or response retains its ownership.

## Storage, upgrades and verification

System state is versioned/checksummed under `mosaico/schedule`, independently
of product blobs. Writes use the existing asynchronous NVS worker. An invalid
or unknown record is preserved and the service rejects changes. Products can
call `mosaico_rt_reminder_import()` once for legacy tasks: an existing system
record wins, including after all tasks have been cancelled.

Remove legacy `self.reminder.*` / `self.timer.*` registrations when migrating.
An older product can temporarily set `CONFIG_MOSAICO_SYSTEM_SCHEDULER=n` to
retain its own tool namespace; the public timer APIs remain available.

The default hands-free capture limit is 30 seconds (configurable up to 60).
Confirmed silence and the three-second no-speech timeout still finish early;
the separate six-second server-receipt guard remains. Existing sdkconfig caches
with `CONFIG_MOSAICO_WAKE_ENDPOINT_MAX_TURN_MS=10000` retain that explicit value:
update it to 30000 or remove just that cached line and reconfigure. Do not clean
the build or remove unrelated settings.

If XiaoZhi starts TTS before invoking tools, the first-audio guard follows the
bounded tool/result windows (15 seconds each, 45 seconds total). Ordinary
responses without tools retain their six-second first-audio guard.

Owners: `mosaico_runtime_scheduler.c`, `mosaico_reminders.c`, `mosaico_countdown.c`,
and board `board_schedule_mcp.c`. Run:

```sh
python3 tools/check_dev.py --sim \
  --tests '^(system_scheduler|system_scheduler_mcp|reminder_model|wake_endpoint_owner|wake_followup_idle_owner|board_voice_manual_turn)$' --no-skip
```

These test independent consumers, default registration with no product hook,
reconnects, partial-allocation cleanup, batches, cancellation, clock/wrap,
migration, pause/resume and notification ownership. Hardware speech, actual
audio playback and UI exit require acoustic verification separately.
