/**
 * mosaico_voice without XiaoZhi (CONFIG_MOSAICO_XIAOZHI_ENABLE off):
 * initialization reports ESP_ERR_NOT_SUPPORTED, queries read zero or an
 * unavailable binding, and every other call does nothing.
 * mosaico_voice_sources.cmake builds this file instead of the owner and
 * its modules.
 */
#include "mosaico_voice.h"

#include <string.h>

#include "sdkconfig.h"

#if !CONFIG_MOSAICO_XIAOZHI_ENABLE

esp_err_t mosaico_voice_init(const mosaico_voice_config_t *config)
{
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}

void mosaico_voice_network_changed(bool online) { (void)online; }
void mosaico_voice_ptt_arm(void) {}
void mosaico_voice_wake_arm(void) {}
void mosaico_voice_barge_arm(void) {}
void mosaico_voice_followup_arm(void) {}
uint32_t mosaico_voice_realtime_barge_begin(void) { return 0; }
bool mosaico_voice_realtime_barge_end(uint32_t request_id)
{
    (void)request_id;
    return false;
}
void mosaico_voice_realtime_barge_cancel(uint32_t request_id)
{
    (void)request_id;
}
uint32_t mosaico_voice_realtime_followup_arm(void) { return 0; }
uint32_t mosaico_voice_realtime_followup_begin(uint32_t token)
{
    (void)token;
    return 0;
}
bool mosaico_voice_realtime_followup_expire(uint32_t token)
{
    (void)token;
    return false;
}
bool mosaico_voice_prompt(const char *utf8_text) { (void)utf8_text; return false; }
void mosaico_voice_ptt_disarm(void) {}
bool mosaico_voice_ptt_start_checked(void) { return false; }
void mosaico_voice_ptt_stop(void) {}
void mosaico_voice_cancel_turn(void) {}
void mosaico_voice_request_session_end(void) {}
uint32_t mosaico_voice_session_end_seq(void) { return 0; }
void mosaico_voice_push_pcm(const int16_t *samples, size_t sample_count)
{
    (void)samples;
    (void)sample_count;
}
esp_err_t mosaico_voice_shutdown(uint32_t timeout_ms) { (void)timeout_ms; return ESP_OK; }
bool mosaico_voice_is_initialized(void) { return false; }
bool mosaico_voice_is_ready(void) { return false; }
uint32_t mosaico_voice_active_tts_generation(void) { return 0; }
uint32_t mosaico_voice_stack_min_free_bytes(void) { return 0; }
void mosaico_voice_get_binding_snapshot(mosaico_voice_binding_snapshot_t *snapshot)
{
    if (snapshot != NULL) {
        memset(snapshot, 0, sizeof(*snapshot));
        snapshot->state = MOSAICO_VOICE_BINDING_UNAVAILABLE;
    }
}
void mosaico_voice_get_downlink_stats(mosaico_voice_downlink_stats_t *stats)
{
    if (stats != NULL) memset(stats, 0, sizeof(*stats));
}

#endif

bool mosaico_voice_binding_retry(void) { return false; }
