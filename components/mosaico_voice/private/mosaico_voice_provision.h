/* Provisioning owns device activation, the transport-config cache and the
 * synchronized account-binding snapshot. It never accesses session state. */
#pragma once

#include "mosaico_voice.h"

typedef struct {
    bool use_mqtt;
    bool use_websocket;
} mosaico_voice_transport_selection_t;

/* The voice owner is the only caller of these cache/HTTP operations. reset is
 * called before starting it; resolve reports activation details synchronously. */
void mosaico_voice_provision_reset(void);
void mosaico_voice_provision_transport_connected(void);
uint32_t mosaico_voice_provision_retry_ms(void);
esp_err_t mosaico_voice_provision_resolve(
        void (*report_activation)(const char *detail, void *ctx),
        void *status_ctx, bool *activation_wait,
        mosaico_voice_transport_selection_t *selection);

/* Publication is owner-serialized. Readers may snapshot from any task, even
 * while the voice service is inactive. Generations survive shutdown/re-init. */
void mosaico_voice_binding_publish(mosaico_voice_binding_state_t state,
                                    const char *code, const char *message);
void mosaico_voice_binding_transition(mosaico_voice_binding_state_t state);
bool mosaico_voice_binding_is_ready(void);
void mosaico_voice_binding_mark_error(void);
void mosaico_voice_binding_snapshot(mosaico_voice_binding_snapshot_t *snapshot);
