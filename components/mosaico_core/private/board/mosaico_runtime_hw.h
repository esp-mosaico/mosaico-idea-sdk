/* Framework-private runtime-to-board hooks. Implemented by mosaico_board;
 * these declarations are never exported on the product include path. */
#pragma once

#include <stddef.h>
#include "mosaico_runtime_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Localized spoken prompts are reserved for destructive actions and major
 * state changes. Frequent interactions continue to use short tonal cues. */
typedef enum {
  MOSAICO_SPOKEN_PROMPT_RESET_HOLD = 0,
  MOSAICO_SPOKEN_PROMPT_RESET_CANCELLED,
  MOSAICO_SPOKEN_PROMPT_XIAOZHI_BOUND,
  MOSAICO_SPOKEN_PROMPT_COUNT,
} mosaico_spoken_prompt_t;

/* Hardware hooks implemented by mosaico_board. */
/* Optional cached platform snapshot for the system status bar. The default
 * hook reports unknown values; implementations must never perform I/O here.
 * Negative battery/time values mean unavailable, not zero or disconnected. */
typedef struct {
  bool wifi_online, wifi_connecting, ai_ready, ai_connecting;
  int battery_percent, hour, minute;
  /* Intentionally disabled by the platform, not temporarily disconnected.
   * Zero preserves the existing service-readiness check for other ports. */
  bool ai_disabled;
  /* The product's AI entry point belongs to ESP-Claw (its provider
   * selection): the voice path is off, and ai_disabled is set with it. */
  bool ai_claw;
} mosaico_chrome_status_t;
/* Only the voice owner can refresh credentials. No network calls from UI. */
bool mosaico_hw_binding_retry(void);
bool mosaico_hw_binding_code(char code[7]);
void mosaico_hw_chrome_status(mosaico_chrome_status_t *out);

extern void mosaico_hw_set_backlight(uint8_t pct);
extern void mosaico_hw_set_volume(uint8_t pct);
/* Play one short system cue (mosaico_ui_cue_t value). Must not block: the
 * platform queues the request and drops it when the speaker is busy with a
 * voice response. Called only while the sounds preference is enabled. */
extern void mosaico_hw_ui_cue(mosaico_ui_cue_t cue);
/* Render one haptic pattern on the vibration motor. Must not block: the
 * platform coalesces requests (latest wins) and renders segment timings from
 * its own tick. Safe to call with the display blanked. */
extern void mosaico_hw_haptic(mosaico_haptic_t pattern);
/* Stop an active pattern and consume any pending request. Must not block. */
extern void mosaico_hw_haptic_stop(void);
/* Queue one localized spoken provisioning instruction for step 0..4. The
 * platform must copy all needed state and return without blocking the UI. */
extern void mosaico_hw_prov_prompt(uint8_t step, bool lang_en);
/* Queue or cancel one low-frequency localized system prompt. Both hooks are
 * non-blocking; cancellation must stop an in-progress prompt promptly. */
extern void mosaico_hw_spoken_prompt(mosaico_spoken_prompt_t prompt, bool lang_en);
extern void mosaico_hw_spoken_prompt_cancel(void);
/* Blank or unblank the panel itself (AMOLED emission off), on top of the
 * runtime's black overlay. The platform must keep its UI thread running while
 * blanked: the lock key, the wake word and the charger all wake the screen
 * through the normal event path. */
extern void mosaico_hw_set_display_off(bool off);
/* Open a hands-free conversation the same way the wake word does: the board
 * claims the capture turn, starts it and publishes MOSAICO_RT_VOICE_WAKE. Used
 * by the lock key hold, which does not stop capture on release. The board
 * serves it under the manual policy (mosaico_hw_set_manual_voice_allowed), so
 * it works while the wake word is denied. */
extern bool mosaico_hw_voice_handsfree_start(void);
extern void mosaico_hw_mic_arm(void);   /* physical key-down consent boundary */
extern void mosaico_hw_mic_disarm(void);
extern bool mosaico_hw_mic_start(void);
extern void mosaico_hw_mic_stop(void);
/* Board hook used by mosaico_rt_voice_cancel_for_interaction(). */
extern void mosaico_hw_voice_cancel(void);
/* Publish the product's wake-word policy before the AFE acquires audio. */
extern void mosaico_hw_set_wake_allowed(bool allowed);
/* Publish the product's MANUAL_PTT policy. It governs the lock-key hands-free
 * turn and its conversation independently of the wake-word policy; the
 * keyword detector stays off while only this one allows voice. */
extern void mosaico_hw_set_manual_voice_allowed(bool allowed);
/* Suspend voice DSP when neither wake word nor manual PTT is allowed. */
extern void mosaico_hw_set_voice_processing_allowed(bool allowed);
extern void mosaico_hw_persist(const mosaico_state_t *s);
extern bool mosaico_hw_restore(mosaico_state_t *inout);
/* System schedules use an independent device-wide record. Restore runs only
 * during startup; save copies into the existing asynchronous NVS queue. */
#define MOSAICO_SCHEDULE_STORAGE_MAX_BYTES 2048u
int mosaico_hw_schedule_restore(void *data, size_t capacity, size_t *size);
bool mosaico_hw_schedule_save(const void *data, size_t size);
bool mosaico_hw_schedule_clock(int64_t *local_seconds);
typedef enum {
  MOSAICO_SCHEDULE_VOICE_UNAVAILABLE = -1,
  MOSAICO_SCHEDULE_VOICE_BUSY = 0,
  MOSAICO_SCHEDULE_VOICE_ACCEPTED = 1,
} mosaico_schedule_voice_result_t;
mosaico_schedule_voice_result_t mosaico_hw_voice_prompt(const char *text);
extern void mosaico_hw_prov_start(void);
extern void mosaico_hw_prov_stop(void);
/* Wi-Fi credentials typed on the device. The request is queued, never
 * blocking; its outcome arrives as mosaico_rt_wifi_change_result(). */
typedef enum {
  MOSAICO_WIFI_REQUEST_ACCEPTED = 0,
  MOSAICO_WIFI_REQUEST_INVALID,   /* the SSID or password is not valid */
  MOSAICO_WIFI_REQUEST_BUSY,      /* setup or another change is running */
} mosaico_wifi_request_t;
extern mosaico_wifi_request_t mosaico_hw_network_connect_request(const char *ssid,
                                                                 const char *password);
/* Networks the station last scanned, strongest first. secured is false for
 * an open network (an empty password). A request starts a station scan when
 * the radio is idle; it does not open the setup SoftAP. */
typedef struct {
  char ssid[33];
  bool secured;
} mosaico_wifi_ap_t;
extern size_t mosaico_hw_network_scan_copy(mosaico_wifi_ap_t *out, size_t capacity);
extern void mosaico_hw_network_scan_request(void);
extern uint32_t mosaico_hw_network_scan_generation(void);
/* The configured station network's SSID; false when there is none. */
extern bool mosaico_hw_network_ssid(char *out, size_t capacity);
/* The address of the product's page on the joined network ("10.18.40.42"),
 * while the device is online and the product serves one; false otherwise. */
extern bool mosaico_hw_network_station_page(char *out, size_t capacity);
/* The ESP-Claw management console runs (a product built with
 * MOSAICO_WITH_ESP_CLAW): the control centre offers its page. */
extern bool mosaico_hw_claw_console(void);
/* The pairing card ended on the device (Cancel or timeout). */
extern void mosaico_hw_pairing_cancelled(void);
extern void mosaico_hw_factory_reset(void);

#ifdef __cplusplus
}
#endif
