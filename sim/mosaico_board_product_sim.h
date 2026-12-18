/** Deterministic host fixtures for the mosaico_board_product service ABI. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mosaico_board_product.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Clear fixtures, queued events, saved state and PCM observations. */
void mosaico_board_sim_reset(void);

/** True after mosaico_board_start_ex() accepted a product configuration. */
bool mosaico_board_sim_is_configured(void);

/**
 * Dispatch at most max_events on the thread that called start_ex().
 *
 * A zero limit drains the complete bounded queue. Calls from another thread
 * are rejected and return zero, preserving the runtime/product owner contract.
 */
size_t mosaico_board_sim_pump_events(size_t max_events);
size_t mosaico_board_sim_pending_events(void);
size_t mosaico_board_sim_dropped_events(void);
size_t mosaico_board_sim_realtime_lease_count(void);
mosaico_board_product_indicator_mode_t mosaico_board_sim_indicator_mode(void);

/** Deterministic Session AP client/preemption controls. */
void mosaico_board_sim_set_session_ap_client_count(uint8_t client_count);
void mosaico_board_sim_preempt_session_ap(void);

/** Replace deterministic service snapshots. Setters are thread-safe. */
void mosaico_board_sim_set_clock(const mosaico_board_clock_snapshot_t *snapshot,
                               bool available);
void mosaico_board_sim_set_network(
        const mosaico_board_network_snapshot_t *snapshot);
void mosaico_board_sim_set_motion(
        const mosaico_board_motion_snapshot_t *snapshot);
void mosaico_board_sim_set_audio_meter(
        const mosaico_board_audio_meter_snapshot_t *snapshot);
void mosaico_board_sim_set_microphone_features(
        const mosaico_board_microphone_features_snapshot_t *snapshot);
void mosaico_board_sim_feed_mic_pcm(const int16_t *mono_pcm,
                                    size_t sample_count);

/** Seed/read the simulator's in-memory persisted product blob. */
bool mosaico_board_sim_seed_state(uint32_t schema_version, const void *data,
                                size_t size);
bool mosaico_board_sim_saved_state(uint32_t *schema_version, void *data,
                                 size_t capacity, size_t *size);
size_t mosaico_board_sim_state_save_count(void);

/** Observe accepted PCM and inject the next/current playback result. */
void mosaico_board_sim_set_pcm_result(esp_err_t result);
size_t mosaico_board_sim_pcm_chunk_count(void);
size_t mosaico_board_sim_pcm_total_samples(void);
size_t mosaico_board_sim_last_pcm(int16_t *samples, size_t capacity);

/** Deterministic continuous-audio focus, allocation and queue controls. */
void mosaico_board_sim_set_product_audio_open_result(esp_err_t result);
void mosaico_board_sim_set_product_audio_focus(bool available);
size_t mosaico_board_sim_product_audio_queued_samples(void);
size_t mosaico_board_sim_drain_product_audio(size_t sample_count);

#ifdef __cplusplus
}
#endif
