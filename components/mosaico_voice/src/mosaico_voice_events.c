#include "mosaico_voice_events.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#if CONFIG_MOSAICO_XIAOZHI_ENABLE

struct mosaico_voice_events {
    portMUX_TYPE lock;
    _Atomic uint32_t epoch;
    mosaico_voice_transport_event_t transport_event;
    uint32_t transport_generation;
    uint32_t disconnect_generation;
    uint32_t observed_transport_generation;
    uint32_t observed_disconnect_generation;
    mosaico_voice_audio_event_t audio_event;
    uint32_t audio_generation;
    uint32_t audio_epoch;
    uint32_t observed_audio_generation;
    uint32_t goodbye_generation;
    uint32_t goodbye_epoch;
    uint32_t goodbye_audio_generation;
    uint32_t observed_goodbye_generation;
};

esp_err_t mosaico_voice_events_create(mosaico_voice_events_t **out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    mosaico_voice_events_t *events = heap_caps_calloc(
            1, sizeof(*events), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (events == NULL) return ESP_ERR_NO_MEM;
    events->lock = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    *out = events;
    return ESP_OK;
}

void mosaico_voice_events_destroy(mosaico_voice_events_t *events)
{
    heap_caps_free(events);
}

void mosaico_voice_events_publish_transport(mosaico_voice_events_t *events,
        mosaico_voice_transport_event_t event)
{
    if (event != MOSAICO_VOICE_TRANSPORT_EVENT_CONNECTED &&
            event != MOSAICO_VOICE_TRANSPORT_EVENT_DISCONNECTED) return;
    portENTER_CRITICAL(&events->lock);
    if (event == MOSAICO_VOICE_TRANSPORT_EVENT_DISCONNECTED) {
        atomic_fetch_add_explicit(&events->epoch, 1u, memory_order_acq_rel);
        events->disconnect_generation++;
    }
    events->transport_event = event;
    events->transport_generation++;
    portEXIT_CRITICAL(&events->lock);
}

void mosaico_voice_events_publish_audio(mosaico_voice_events_t *events,
        mosaico_voice_audio_event_t event)
{
    if (event != MOSAICO_VOICE_AUDIO_EVENT_OPENED &&
            event != MOSAICO_VOICE_AUDIO_EVENT_CLOSED) return;
    portENTER_CRITICAL(&events->lock);
    events->audio_epoch = atomic_load_explicit(&events->epoch, memory_order_relaxed);
    events->audio_event = event;
    events->audio_generation++;
    portEXIT_CRITICAL(&events->lock);
}

void mosaico_voice_events_publish_goodbye(mosaico_voice_events_t *events,
        uint32_t audio_generation)
{
    portENTER_CRITICAL(&events->lock);
    events->goodbye_audio_generation = audio_generation;
    events->goodbye_epoch = atomic_load_explicit(&events->epoch, memory_order_relaxed);
    events->goodbye_generation++;
    portEXIT_CRITICAL(&events->lock);
}

mosaico_voice_events_transport_t mosaico_voice_events_take_transport(
        mosaico_voice_events_t *events)
{
    mosaico_voice_events_transport_t result = {0};
    portENTER_CRITICAL(&events->lock);
    result.epoch = atomic_load_explicit(&events->epoch, memory_order_relaxed);
    result.serial = events->transport_generation;
    result.disconnected = events->disconnect_generation !=
            events->observed_disconnect_generation;
    events->observed_disconnect_generation = events->disconnect_generation;
    if (events->transport_generation != events->observed_transport_generation) {
        result.event = events->transport_event;
        events->observed_transport_generation = events->transport_generation;
    }
    portEXIT_CRITICAL(&events->lock);
    return result;
}

bool mosaico_voice_events_transport_current(mosaico_voice_events_t *events,
        const mosaico_voice_events_transport_t *snapshot)
{
    if (snapshot == NULL) return false;
    portENTER_CRITICAL(&events->lock);
    bool current = snapshot->serial == events->transport_generation &&
            snapshot->epoch == atomic_load_explicit(&events->epoch, memory_order_relaxed);
    portEXIT_CRITICAL(&events->lock);
    return current;
}

bool mosaico_voice_events_disconnect_pending(mosaico_voice_events_t *events)
{
    portENTER_CRITICAL(&events->lock);
    bool pending = events->disconnect_generation !=
            events->observed_disconnect_generation;
    portEXIT_CRITICAL(&events->lock);
    return pending;
}

mosaico_voice_audio_event_t mosaico_voice_events_take_audio(
        mosaico_voice_events_t *events, bool transport_connected)
{
    mosaico_voice_audio_event_t result = MOSAICO_VOICE_AUDIO_EVENT_NONE;
    portENTER_CRITICAL(&events->lock);
    if (events->audio_generation != events->observed_audio_generation) {
        events->observed_audio_generation = events->audio_generation;
        if (transport_connected && events->audio_epoch ==
                atomic_load_explicit(&events->epoch, memory_order_relaxed)) {
            result = events->audio_event;
        }
    }
    portEXIT_CRITICAL(&events->lock);
    return result;
}

bool mosaico_voice_events_take_goodbye(mosaico_voice_events_t *events,
        bool audio_active, uint32_t audio_generation,
        mosaico_voice_events_goodbye_t *out)
{
    if (out == NULL) return false;
    *out = (mosaico_voice_events_goodbye_t){0};
    bool accepted = false;
    portENTER_CRITICAL(&events->lock);
    if (events->goodbye_generation != events->observed_goodbye_generation) {
        events->observed_goodbye_generation = events->goodbye_generation;
        if (audio_active && audio_generation != 0 &&
                events->goodbye_audio_generation == audio_generation &&
                events->goodbye_epoch ==
                        atomic_load_explicit(&events->epoch, memory_order_relaxed)) {
            out->epoch = events->goodbye_epoch;
            out->audio_generation = events->goodbye_audio_generation;
            accepted = true;
        }
    }
    portEXIT_CRITICAL(&events->lock);
    return accepted;
}

void mosaico_voice_events_discard_goodbye(mosaico_voice_events_t *events)
{
    portENTER_CRITICAL(&events->lock);
    events->observed_goodbye_generation = events->goodbye_generation;
    portEXIT_CRITICAL(&events->lock);
}

void mosaico_voice_events_advance_epoch(mosaico_voice_events_t *events)
{
    portENTER_CRITICAL(&events->lock);
    atomic_fetch_add_explicit(&events->epoch, 1u, memory_order_acq_rel);
    portEXIT_CRITICAL(&events->lock);
}

uint32_t mosaico_voice_events_epoch(const mosaico_voice_events_t *events)
{
    return atomic_load_explicit(&events->epoch, memory_order_acquire);
}

const _Atomic uint32_t *mosaico_voice_events_epoch_sequence(
        const mosaico_voice_events_t *events)
{
    return &events->epoch;
}

#endif
