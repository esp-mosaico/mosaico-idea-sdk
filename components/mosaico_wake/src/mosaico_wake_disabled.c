/**
 * The wake pipeline without the wake word (CONFIG_MOSAICO_WAKE_WORD_ENABLE
 * off): initialization reports ESP_ERR_NOT_SUPPORTED, the status reads
 * zero and every other entry point does nothing. The build compiles this
 * file instead of mosaico_wake.c and its companions.
 */
#include "mosaico_wake.h"

#include <string.h>

#include "sdkconfig.h"

#if !CONFIG_MOSAICO_WAKE_WORD_ENABLE

esp_err_t mosaico_wake_init(const mosaico_wake_config_t *config)
{
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t mosaico_wake_deinit(void) { return ESP_OK; }
esp_err_t mosaico_wake_feed_rmnm(const int16_t *interleaved,
                               size_t samples_per_channel)
{
    (void)interleaved;
    (void)samples_per_channel;
    return ESP_ERR_NOT_SUPPORTED;
}
uint32_t mosaico_wake_capture_phase_serial(void) { return 0; }
void mosaico_wake_feed_phase_guard(uint32_t before, uint32_t after)
{
    (void)before;
    (void)after;
}
void mosaico_wake_set_voice_ready(bool ready) { (void)ready; }
void mosaico_wake_set_manual_turn_ready(bool ready) { (void)ready; }
void mosaico_wake_allow_rearm(void) {}
void mosaico_wake_set_speech_barge_allowed(bool allowed) { (void)allowed; }
void mosaico_wake_cancel_turn(void) {}
bool mosaico_wake_request_manual_turn(void) { return false; }
bool mosaico_wake_followup_arm(uint32_t generation, uint32_t timeout_ms)
{
    (void)generation;
    (void)timeout_ms;
    return false;
}
bool mosaico_wake_followup_arm_until(uint32_t generation,
                                   uint32_t timeout_ms,
                                   int64_t hard_deadline_us)
{
    (void)generation;
    (void)timeout_ms;
    (void)hard_deadline_us;
    return false;
}
void mosaico_wake_followup_cancel(uint32_t generation) { (void)generation; }
bool mosaico_wake_followup_finish_idle(uint32_t generation) { (void)generation; return false; }
void mosaico_wake_capture_discontinuity(void) {}
void mosaico_wake_set_processing_enabled(bool enabled) { (void)enabled; }
void mosaico_wake_set_playback_reference_active(bool active) { (void)active; }
void mosaico_wake_get_status(mosaico_wake_status_t *status)
{
    if (status != NULL) {
        memset(status, 0, sizeof(*status));
    }
}
const char *mosaico_wake_phrase(void) { return ""; }

#endif
