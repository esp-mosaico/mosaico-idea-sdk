/* Framework-private board-to-runtime injection. Products include
 * mosaico_runtime.h and queue copied work through mosaico_board_product.h.
 * Every mutation here runs on the runtime owner thread. Startup and physical
 * input are exclusively owned by the board's GSP pump. */
#pragma once

#include "mosaico_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Voice-session events are intentionally independent from mosaico_voice's
 * transport/codec types.  The board translates its worker-task status into
 * this small UI contract before queueing it onto the runtime's thread. */
typedef enum {
  MOSAICO_RT_VOICE_OFFLINE = 0,
  MOSAICO_RT_VOICE_CONNECTING,
  MOSAICO_RT_VOICE_ACTIVATION,
  MOSAICO_RT_VOICE_READY,
  MOSAICO_RT_VOICE_LISTENING,
  MOSAICO_RT_VOICE_PROCESSING,
  MOSAICO_RT_VOICE_SPEAKING,
  MOSAICO_RT_VOICE_USER_TEXT,
  MOSAICO_RT_VOICE_ASSISTANT_TEXT,
  MOSAICO_RT_VOICE_ERROR,
  /* Local wake recognition; the board supplies the detected phrase. */
  MOSAICO_RT_VOICE_WAKE,
  MOSAICO_RT_VOICE_PROMPT, /* New product text turn; never arms microphone. */
} mosaico_rt_voice_status_t;

/* Idempotently stop product-owned work and release all microphone ownership.
 * Call from the runtime's thread before system-service teardown.
 * on_stop() must synchronously quiesce product event producers. */
void mosaico_rt_stop_product(void);
void mosaico_rt_tick(uint32_t now_ms);          /* Call at least every 16 ms. */

/* Input injection in native MOSAICO_SPEC_SCREEN_D square coordinates. */
void mosaico_rt_touch(int16_t x, int16_t y, bool pressed, uint32_t now_ms);
/* key 0 = lock key (system semantics: single click backs out, double click
 * returns home, hold invokes hands-free voice); key 1 = action key, which
 * carries no system semantics and only forwards raw edges to the product.
 * A key-down edge interrupts lower-priority gestures. */
void mosaico_rt_key(uint8_t key, bool pressed, uint32_t now_ms);
/* Sensor events are forwarded to the adapter without suspending gestures. */
void mosaico_rt_sense(mosaico_sense_evt_t evt);

/* System panel cache and activity accounting. */
void mosaico_rt_touch_panel(void);

/* External power inhibits only automatic idle screen-off. */
void mosaico_rt_set_external_power(bool present);
/* Report the battery's charging direction (its trend) and percentage (-1:
 * unknown). While charging, screen-off shows the charging screen briefly
 * before the panel goes dark. */
void mosaico_rt_set_charging(bool charging, int percent);
/* The outcome of a Wi-Fi credential change the runtime asked for
 * (mosaico_hw_network_connect_request()). */
typedef enum {
  MOSAICO_WIFI_CHANGE_CONNECTED = 0,
  MOSAICO_WIFI_CHANGE_CONNECTED_UNSAVED,  /* joined, but Wi-Fi flash kept the old one */
  MOSAICO_WIFI_CHANGE_FAILED,             /* the previous network was restored */
  MOSAICO_WIFI_CHANGE_BUSY,               /* setup or another change was running */
} mosaico_wifi_change_result_t;
void mosaico_rt_wifi_change_result(mosaico_wifi_change_result_t result);
/* A pairing code for a web client, full screen until timeout_ms passes,
 * the device's Cancel (mosaico_hw_pairing_cancelled()) or hide. The code
 * is six ASCII digits. Wakes the screen. */
bool mosaico_rt_pairing_show(const char *code, uint32_t timeout_ms);
void mosaico_rt_pairing_hide(void);
/* Cancel the complete active voice conversation because of a direct system
 * interaction. The connected transport remains ready for a later turn;
 * capture/playback ownership and voice chrome are released immediately.
 * Returns true only when an active turn was cancelled. Screen DOWN invokes
 * this automatically before the touch is classified as a tap or gesture. */
bool mosaico_rt_voice_cancel_for_interaction(void);

/* Dispatch one fully copied board event on the runtime owner thread. */
bool mosaico_rt_product_dispatch(const mosaico_product_event_t *event);

/* Boot, provisioning, and onboarding. */
void mosaico_rt_boot_begin(bool provisioned, uint32_t now_ms);
/* Report provisioning progress on the runtime's thread: 0..4, where 4 is failure. */
void mosaico_rt_prov_step(uint8_t step, const char *detail_or_null);
/* Hide a pending activation card after the user explicitly chooses to finish
 * setup in the background. A later Settings visit makes the card visible
 * again; the voice service continues binding retries independently. */
void mosaico_rt_voice_activation_defer(void);

/* Update the AI voice chrome. The optional detail is copied synchronously;
 * callback-owned text may be released as soon as this function returns.
 * ACTIVATION uses detail for the six-digit code and opens the first-use
 * XiaoZhi binding surface (the on-device console QR is an optional fallback,
 * not a second required provisioning scan). USER_TEXT and ASSISTANT_TEXT show
 * a bounded persistent transcript, ERROR shows its reason, and WAKE reports a
 * board-preauthorized hands-free listening turn.
 * Like every mosaico_rt_* mutation, call this only on the runtime's thread. */
void mosaico_rt_voice_event(mosaico_rt_voice_status_t status,
                          const char *detail_or_null);

/* Presentation only. No microphone, scheduler or product voice events. */
void mosaico_rt_voice_media(bool notification, const char *text);
/* Render-task only. Returns true when the system card owns the prompt. */
bool mosaico_rt_voice_camera_wait(bool waiting);
/* Render-task only. A counter preserves short-lived timer completion edges. */
uint32_t mosaico_rt_timer_completions(void);

#ifdef __cplusplus
}
#endif
