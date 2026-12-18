/* Coherent SDK event mailboxes. These callbacks only publish; the session
 * task owns SDK calls, status, and the lifetime of every returned snapshot. */
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct mosaico_voice_events mosaico_voice_events_t;

typedef enum {
    MOSAICO_VOICE_TRANSPORT_EVENT_NONE = 0,
    MOSAICO_VOICE_TRANSPORT_EVENT_CONNECTED,
    MOSAICO_VOICE_TRANSPORT_EVENT_DISCONNECTED,
} mosaico_voice_transport_event_t;

typedef enum {
    MOSAICO_VOICE_AUDIO_EVENT_NONE = 0,
    MOSAICO_VOICE_AUDIO_EVENT_OPENED,
    MOSAICO_VOICE_AUDIO_EVENT_CLOSED,
} mosaico_voice_audio_event_t;

typedef struct {
    /* A later CONNECTED may replace the latest value, but never this edge. */
    bool disconnected;
    mosaico_voice_transport_event_t event;
    uint32_t epoch;
    uint32_t serial;
} mosaico_voice_events_transport_t;

typedef struct {
    uint32_t epoch;
    uint32_t audio_generation;
} mosaico_voice_events_goodbye_t;

/* The internal short lock covers all payloads, publication serials, and their
 * observed serials. Calls do not invoke SDK operations or user callbacks.
 * Destroy only after producers and all borrowers of epoch_sequence drain. */
esp_err_t mosaico_voice_events_create(mosaico_voice_events_t **out);
void mosaico_voice_events_destroy(mosaico_voice_events_t *events);

void mosaico_voice_events_publish_transport(mosaico_voice_events_t *events,
        mosaico_voice_transport_event_t event);
void mosaico_voice_events_publish_audio(mosaico_voice_events_t *events,
        mosaico_voice_audio_event_t event);
void mosaico_voice_events_publish_goodbye(mosaico_voice_events_t *events,
        uint32_t audio_generation);

/* Sticky disconnect and the latest transport value are consumed together.
 * Process the disconnect first. A callback published while handling this
 * snapshot remains pending for the next take; its state is never observed
 * ahead of its payload. Audio/goodbye must be taken at their processing sites,
 * after transport handling and any reentrant close have finished. */
mosaico_voice_events_transport_t mosaico_voice_events_take_transport(
        mosaico_voice_events_t *events);
/* Terminal handling may invoke blocking status/SDK work. Revalidate before
 * applying the latest value, so a newer disconnect cannot be overwritten by
 * a CONNECTED snapshot taken before that work. This probe consumes nothing. */
bool mosaico_voice_events_transport_current(mosaico_voice_events_t *events,
        const mosaico_voice_events_transport_t *snapshot);
bool mosaico_voice_events_disconnect_pending(mosaico_voice_events_t *events);

/* A stale/disabled acknowledgement is still consumed. CLOSED is only an
 * acknowledgement; the coordinator must not let it overwrite a newer open. */
mosaico_voice_audio_event_t mosaico_voice_events_take_audio(
        mosaico_voice_events_t *events, bool transport_connected);

/* Consume exactly the published goodbye, accepting only the current nonzero
 * audio generation in the current transport epoch. The caller owns the later
 * TTS-drain transaction and records the returned accepted identity. */
bool mosaico_voice_events_take_goodbye(mosaico_voice_events_t *events,
        bool audio_active, uint32_t audio_generation,
        mosaico_voice_events_goodbye_t *out);
/* Call after synchronous SDK close. Late esp_event deliveries remain pending
 * and are rejected by their copied audio generation at the next take. */
void mosaico_voice_events_discard_goodbye(mosaico_voice_events_t *events);

/* Local teardown advances the same boundary as a delivered DISCONNECTED.
 * The callback may advance it again; it must not be reset on reconnect. */
void mosaico_voice_events_advance_epoch(mosaico_voice_events_t *events);
uint32_t mosaico_voice_events_epoch(const mosaico_voice_events_t *events);
const _Atomic uint32_t *mosaico_voice_events_epoch_sequence(
        const mosaico_voice_events_t *events);
