/**
 * Internal board service contracts, not exposed to products.
 * Event producers may run on any task. board_events.c drains their copied
 * values on the UI's owner task before calling the runtime.
 */
#pragma once

void board_device_mcp_pump(void);

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_codec_dev.h"
#include "board_audio_playback_epoch.h"
#include "board_voice_wake_admission.h"
#include "mosaico_board_product.h"
#include "mosaico_runtime_board.h"
#include "mosaico_runtime_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Event ingress, owned by board_events.c. */
void board_post_key(uint8_t key, bool pressed);              /* 0=左 1=右，原始沿 */
void board_post_prov_step(uint8_t step, const char *detail); /* 0..4；detail 可 NULL，入队时定长拷贝 */
/* The outcome of a station credential change (mosaico_wifi_change_result_t). */
void board_post_wifi_change(uint8_t result);
void board_post_voice(mosaico_rt_voice_status_t status, const char *detail);

/* ── 音频（board_audio.c）：I2S 16k/32-bit 双工双 codec + RMNM AFE ── */
bool board_audio_init(void);                      /* 失败=无音频，可降级运行 */
esp_codec_dev_handle_t board_audio_speaker(void); /* 音量 HOOK 用；未就绪返 NULL */
void board_audio_set_volume(uint8_t pct);          /* zero gates PCM now; codec converges async */
bool board_audio_capture_available(void);          /* true only after fresh pre-roll is rebuilt */
void board_audio_set_voice_processing_allowed(bool allowed);
uint32_t board_audio_stack_min_free_bytes(void);
void board_audio_barge_in(void);                   /* non-blocking; mutes TTS from audio-task context */
board_audio_playback_epoch_t board_audio_prepare_response(void);
bool board_audio_playback_epoch_is_current(
        board_audio_playback_epoch_t epoch);
bool board_audio_cancel_playback_epoch(
        board_audio_playback_epoch_t epoch);
void board_audio_schedule_product_effect_reference_tail(uint64_t token);
void board_audio_cancel_product_effect_reference_tail(void);
bool board_audio_ptt_start(void);                  /* refuses while capture is unavailable */
void board_audio_ptt_stop(void);
esp_err_t board_audio_play_mono_admitted(
        const int16_t *samples, size_t sample_count,
        uint32_t sample_rate_hz, board_audio_playback_epoch_t epoch);

/* Continuous product stream: PSRAM-only resources, one fixed-period writer. */
bool board_product_audio_service_init(void);
bool board_product_audio_stream_is_open(void);
bool board_product_audio_focused(void);
void board_product_audio_focus_changed(bool available);
bool board_product_audio_period_is_current(uint32_t lifecycle_epoch,
                                           uint32_t focus_epoch);
bool board_product_audio_shutdown(void);

/* ── XiaoZhi voice bridge（board_voice.c） ── */
bool board_voice_init(const mosaico_board_mcp_config_t *mcp_config,
                      mosaico_board_ai_provider_t provider);
/* ESP-Claw owns the AI entry point: board_voice_init() left XiaoZhi off. */
bool board_voice_claw_owns_ai(void);
void board_voice_network_changed(bool online);
void board_voice_ptt_arm(void);
void board_voice_ptt_disarm(void);
/* Stop or restart CO5300 emission without stopping GSP's present, so the
 * key/voice/power wake paths keep running while the screen is dark. */
void board_display_set_blank(bool blank);
bool board_voice_ptt_start(void);
void board_voice_ptt_stop(void);
void board_voice_capture_lost(void);
void board_voice_cancel_turn(void);
bool board_voice_wake_start(board_voice_wake_origin_t origin);
void board_voice_wake_stop(void);
void board_voice_followup_speech(uint32_t generation);
void board_voice_followup_timeout(uint32_t generation);
esp_err_t board_voice_play_product_stream_pcm(const int16_t *mono_pcm,
                                              size_t sample_count,
                                              uint32_t lifecycle_epoch,
                                              uint32_t focus_epoch);
void board_voice_cancel_product_stream_period(uint32_t lifecycle_epoch,
                                              uint32_t focus_epoch);
void board_voice_stop_product_stream(void);
void board_voice_set_product_stream_reference(bool active);
void board_voice_product_effect_reference_drained(uint64_t token);
void board_voice_set_wake_allowed(bool allowed);
/* The product's manual (lock-key) permission; it governs a lock-key turn
 * and its conversation independently of the wake-word permission. */
void board_voice_set_manual_allowed(bool allowed);
/* Plays a short cue; best-effort. A cue preempted mid-play still returns
 * ESP_OK once anything was audible — out_played_samples (optional) reports how
 * much actually played so a caller with replay semantics can detect the
 * truncation exactly. */
esp_err_t board_voice_play_ui_cue_pcm(const int16_t *mono_pcm,
                                      size_t sample_count,
                                      size_t *out_played_samples);
bool board_voice_shutdown(uint32_t timeout_ms);
uint32_t board_voice_stack_min_free_bytes(void);

/* System UI cue playback (mosaico_hw_ui_cue). Best-effort by design. */
/* Product event timestamps in the runtime clock (the FreeRTOS tick, that of
 * on_frame's now), readable from any task. */
uint32_t board_ui_clock_ms(void);
bool board_ui_cue_init(void);
void board_ui_cue_post(uint8_t cue);                /* non-blocking, any task */
void board_prov_prompt_post(uint8_t step, bool lang_en); /* non-blocking */
void board_spoken_prompt_post(mosaico_spoken_prompt_t prompt, bool lang_en);
void board_spoken_prompt_cancel(void);
void board_ui_cue_mix_period(int16_t *samples, size_t sample_count);

/* ── IMU（board_imu.c）：BMI270 摇一摇 → mosaico_board_post_sense(SHAKE) ── */
bool board_imu_init(void);                        /* ⚠ 必须在 board_audio_init 之后（codec 复位共享 I2C） */

/* ── 持久化（board_store.c / board_vibe_shared.c）：NVS blob + provisioned 独立 key ── */
#define BOARD_VIBE_SYNC_VALID     0x80000000u
#define BOARD_WIFI_REMEMBERED_MAX 4u
typedef struct {
    char ssid[33];
    char password[65];
} board_wifi_profile_t;

bool board_store_init(void);                          /* starts the non-blocking NVS worker */
bool board_store_deinit(void);                        /* drains/stops worker before factory reset */
bool board_store_restore(mosaico_state_t *inout);   /* 无有效存档返 false（用默认值） */
void board_store_persist(const mosaico_state_t *s); /* non-blocking enqueue; runtime already throttles */
bool board_store_product_configure(const char *product_id,
                                   const mosaico_board_product_state_t *state);
bool board_store_product_save(void);
int board_store_schedule_restore(void *data, size_t capacity, size_t *size);
bool board_store_schedule_save(const void *data, size_t size);
bool board_store_get_provisioned(void);
bool board_store_set_provisioned(bool on);        /* synchronous critical marker commit */
uint32_t board_vibe_shared_sync_state(const mosaico_state_t *st);
bool board_vibe_shared_merge_state(mosaico_state_t *merged, bool has_local,
                                   bool has_sync, uint32_t vibe_sync,
                                   bool *vibe_changed);
size_t board_store_read_shared_wifi_profiles(
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX]);
bool board_store_read_shared_wifi(char ssid[33], char password[65]);
bool board_store_has_shared_wifi(void);
bool board_store_write_shared_wifi(const char *ssid, const char *password);
bool board_store_remove_shared_wifi(const char *ssid, bool clear_active_shared);
bool board_store_promote_shared_wifi(const char *ssid);
bool board_store_clear_shared_wifi(void);
bool board_store_shared_wifi_was_synced(void);
esp_err_t board_store_factory_reset(void);
bool board_network_is_remembered_ssid(const char *ssid);

/* SNTP/time owner. It is initialized after esp-netif and is deinitialized
 * before the network service destroys its netifs. */
bool board_clock_init(const mosaico_board_clock_config_t *config);
void board_clock_deinit(void);

/* Power policy: no task is created. The UI pump polls cached state and an
 * external fuel-gauge owner may publish a coarse 0..100 percentage. */
void board_power_init(void);
void board_power_report_battery_percent(int percent);
bool board_power_get_battery_percent(int *out_percent);
typedef struct {
    bool available;
    bool charging;
    uint8_t state_of_charge;
} board_power_snapshot_t;
/* Read-only: the charge trend advances only in board_power_keep_awake(), at
 * its 8-second sampling cadence, which the pump calls first. */
bool board_power_get_snapshot(board_power_snapshot_t *out);
bool board_power_keep_awake(void);

/* ESP32-S31 core supply (board_supply.c): raises the 1.1 V regulator that
 * an older Recovery bootloader leaves low, before app_main, and makes every
 * restart hand the regulator back from ESP-IDF's PVT auto dbias.
 * board_supply_dbias() is the PVT's current dbias, or -1 while the dbias is
 * fixed; board_supply_report() logs it with how far the previous boot's
 * start-up and restart got. */
void board_supply_include(void);
int board_supply_dbias(void);
void board_supply_report(void);

/* Single GPIO indicator. It is ticked by the existing UI pump and
 * never creates a product-specific task. */
bool board_indicator_init(void);
void board_indicator_tick(uint32_t now_ms);

/* Haptic pattern renderer (vibration motor). Post is non-blocking from any
 * task (latest wins); the pump renders segments via board_haptic_tick and
 * board_haptic_stop forces the motor off (shutdown path). */
void board_haptic_post(uint8_t pattern);
void board_haptic_tick(uint32_t now_ms);
void board_haptic_stop(void);
void board_indicator_deinit(void);

/* ── Wi-Fi + SoftAP/HTTP provisioning（board_network.c） ── */
bool board_network_init(const mosaico_board_portal_config_t *portal);
bool board_network_has_credentials(void);
bool board_network_is_online(void);
void board_network_set_realtime(bool enabled);       /* coalesced event-loop request */
/* Tear the association down and re-associate. The escape hatch for a netif
 * that still reports "connected" while every new socket times out — a state
 * only a reboot cleared in the field. Coalesced onto the event loop. */
void board_network_reassociate(const char *why);
bool board_network_shutdown(void);
void board_prov_start(void);                      /* 可重入：面板「配网」再次触发时重走 */
void board_prov_stop(void);                       /* non-blocking owner-task cancellation */

/* Local discovery / captive-portal helpers (board_mdns.c). The captive DNS
 * responder itself is declared in board_prov_dns.h. */
bool board_mdns_start(const char *hostname, const char *instance);
void board_mdns_stop(void);

#ifdef __cplusplus
}
#endif
