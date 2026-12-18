/* Production uplink transitions; inputs are injected through its private API.
 * The PCM fake supplies wrapped sequence ranges without writing 2^32 samples. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "test_rtos.h"
#include "mosaico_voice_uplink.h"

#define FRAME MOSAICO_VOICE_UPLINK_FRAME_SAMPLES
struct mosaico_voice_pcm { uint32_t capacity, cursor; };
struct mosaico_voice_codec { unsigned unused; };
static struct mosaico_voice_pcm pcm = {32768, 0};
static struct mosaico_voice_codec codec;
static int allocations;
static bool fail_allocation;
static bool fail_psram;
static unsigned psram_allocations;
static int64_t now, encode_time;
static esp_err_t send_error, encode_error;
static esp_err_t reset_error;
static unsigned encoder_resets;
static unsigned calls;
static size_t encoded_size = 32;
static int16_t encoded_pcm[FRAME];

void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    if (fail_allocation) return NULL;
    if (caps & MALLOC_CAP_SPIRAM) {
        assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        assert(n * size == FRAME * sizeof(int16_t));
        if (fail_psram) return NULL;
        psram_allocations++;
    }
    void *p = calloc(n, size);
    if (p) allocations++;
    return p;
}
void heap_caps_free(void *p) { if (p) { allocations--; free(p); } }
int64_t esp_timer_get_time(void) { return now; }
const char *esp_err_to_name(esp_err_t error) { return "test"; }
uint32_t mosaico_voice_pcm_capacity(const mosaico_voice_pcm_t *p) { return p->capacity; }
uint32_t mosaico_voice_pcm_cursor(const mosaico_voice_pcm_t *p) { return p->cursor; }
void mosaico_voice_pcm_copy(const mosaico_voice_pcm_t *p, uint32_t start, int16_t *out, size_t size)
{
    assert(size <= FRAME);
    for (size_t i = 0; i < size; i++) out[i] = (int16_t)((start + i) % 30000u + 1u);
}
esp_err_t mosaico_voice_codec_encode(mosaico_voice_codec_t *c,
        const int16_t *samples, size_t count, const uint8_t **out, size_t *size)
{
    assert(count == FRAME);
    memcpy(encoded_pcm, samples, sizeof(encoded_pcm));
    now += encode_time;
    *out = (const uint8_t *)encoded_pcm; *size = encoded_size;
    return encode_error;
}
esp_err_t mosaico_voice_codec_reset_encoder(mosaico_voice_codec_t *c)
{
    assert(c == &codec);
    encoder_resets++;
    return reset_error;
}
static esp_err_t send_frame(const uint8_t *data, size_t size, void *arg)
{
    assert(arg == &calls && data == (const uint8_t *)encoded_pcm);
    calls++; return send_error;
}
static void reset(mosaico_voice_uplink_t *owner)
{
    now = 1000000; encode_time = 0; send_error = ESP_OK; encode_error = ESP_OK;
    calls = 0; pcm.cursor = 0; encoded_size = 32;
    reset_error = ESP_OK; encoder_resets = 0;
    mosaico_voice_uplink_reset(owner, true);
    mosaico_voice_uplink_start(owner, now);
}
static void test_silent_return_route_primer(mosaico_voice_uplink_t *owner)
{
    reset(owner);
    pcm.cursor = 12345;
    memset(encoded_pcm, 0x55, sizeof encoded_pcm);
    assert(mosaico_voice_uplink_prime(NULL) == ESP_ERR_INVALID_ARG);
    assert(mosaico_voice_uplink_prime(owner) == ESP_OK);
    assert(encoder_resets == 1 && calls == 1 && pcm.cursor == 12345);
    for (unsigned i = 0; i < FRAME; ++i) assert(encoded_pcm[i] == 0);
    reset(owner); reset_error = ESP_FAIL;
    assert(mosaico_voice_uplink_prime(owner) == ESP_FAIL && calls == 0);
    reset(owner); encode_error = ESP_FAIL;
    assert(mosaico_voice_uplink_prime(owner) == ESP_FAIL && calls == 0);
    reset(owner); send_error = ESP_ERR_NOT_FINISHED;
    assert(mosaico_voice_uplink_prime(owner) == ESP_ERR_NOT_FINISHED && calls == 1);
}
static mosaico_voice_uplink_capture_t capture(uint32_t start, uint32_t end)
{
    return (mosaico_voice_uplink_capture_t){.read_seq = start,
        .release_seq = end, .stop_pending = true};
}
static void test_pacing(mosaico_voice_uplink_t *owner)
{
    reset(owner); pcm.cursor = FRAME * 4;
    mosaico_voice_uplink_capture_t c = {0};
    encode_time = 20000;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_ADVANCED);
    assert(calls == 1 && c.read_seq == FRAME);
    now = 1059999;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_WAIT);
    now++;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_ADVANCED);
    assert(calls == 2); /* Absolute 60 ms clock, not send-completion + 60 ms. */
    now = 1120000; encode_time = 80000;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_ADVANCED);
    assert(now == 1200000);
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_WAIT);
    now = 1259999;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_WAIT);
    now++;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_ADVANCED);
    assert(calls == 4);
}
static void test_manual_boundaries(mosaico_voice_uplink_t *owner)
{
    for (unsigned samples = 123; samples <= FRAME; samples += FRAME - 123) {
        reset(owner); pcm.cursor = samples;
        mosaico_voice_uplink_capture_t c = capture(0, samples);
        send_error = ESP_ERR_NOT_FINISHED;
        assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_FAILED);
        assert(calls == 1 && c.read_seq == 0); /* No retry, no STOP submission. */
        assert(mosaico_voice_uplink_degraded(owner));
    }
    reset(owner); pcm.cursor = 123;
    mosaico_voice_uplink_capture_t c = capture(0, 123);
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_FINISHED);
    assert(calls == 1 && c.read_seq == 123 && encoded_pcm[122] == 123);
    for (unsigned i = 123; i < FRAME; i++) assert(encoded_pcm[i] == 0);
    reset(owner); pcm.cursor = 123; c = capture(0, 123); c.realtime = true;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_FINISHED);
    assert(calls == 0 && c.read_seq == 0); /* Local END must not pad realtime. */
    reset(owner); pcm.cursor = FRAME; c = (mosaico_voice_uplink_capture_t){0};
    c.duration_deadline_us = now;
    mosaico_voice_uplink_result_t r = mosaico_voice_uplink_step(owner, &c);
    assert(r.duration_limited && c.stop_pending && c.release_seq == FRAME);
    now += 60000;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_FINISHED);
    reset(owner); pcm.cursor = FRAME; c = (mosaico_voice_uplink_capture_t){0};
    encode_error = ESP_FAIL;
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_FAILED);
    assert(calls == 0);
    encode_error = ESP_OK; encoded_size = 1401;
    assert(mosaico_voice_uplink_step(owner, &c).error == ESP_ERR_INVALID_SIZE);
    assert(calls == 0);
}
static void test_sequence_boundaries(mosaico_voice_uplink_t *owner)
{
    reset(owner); pcm.cursor = 500;
    mosaico_voice_uplink_capture_t c = capture(UINT32_MAX - 459u, 500);
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_ADVANCED);
    assert(c.read_seq == 500 && calls == 1);
    reset(owner); pcm.cursor = 1; c = capture(2, 3);
    assert(mosaico_voice_uplink_step(owner, &c).error == ESP_ERR_INVALID_SIZE);
    assert(calls == 0);
    reset(owner); pcm.cursor = 40000; c = capture(0, 1);
    assert(mosaico_voice_uplink_step(owner, &c).error == ESP_ERR_TIMEOUT);
    assert(calls == 0);
    c = (mosaico_voice_uplink_capture_t){0};
    assert(mosaico_voice_uplink_step(owner, &c).action == MOSAICO_UPLINK_ADVANCED);
    assert(c.read_seq == 40000u - (pcm.capacity - FRAME - 320u) + FRAME);
}
static void test_pressure(mosaico_voice_uplink_t *owner)
{
    reset(owner); pcm.cursor = FRAME * 20;
    mosaico_voice_uplink_capture_t c = {0};
    for (unsigned i = 0; i < 17; i++) {
        send_error = i % 2 == 0 ? ESP_ERR_NOT_FINISHED : ESP_OK;
        mosaico_voice_uplink_action_t action = mosaico_voice_uplink_step(owner, &c).action;
        assert(action == (i == 16 ? MOSAICO_UPLINK_FAILED : MOSAICO_UPLINK_ADVANCED));
        now += 60000;
    }
    mosaico_voice_uplink_stats_t stats = mosaico_voice_uplink_stats(owner, false);
    assert(stats.attempts == 17 && stats.sent == 8 && stats.drops == 9);
    reset(owner); mosaico_voice_uplink_promote(owner);
    for (unsigned i = 0; i < 100; i++) {
        send_error = i % 4 == 0 ? ESP_ERR_NOT_FINISHED : ESP_OK;
        mosaico_voice_uplink_result_t sent = mosaico_voice_uplink_send_realtime(owner, 0, FRAME);
        assert(sent.action == MOSAICO_UPLINK_ADVANCED && sent.live_audio == (send_error == ESP_OK));
        now += 60000;
    }
    stats = mosaico_voice_uplink_stats(owner, true);
    assert(stats.drops == 25 && stats.sent == 75); /* Old loss ages out. */
    reset(owner);
    for (unsigned i = 0; i < 15; i++) {
        send_error = i % 2 == 0 ? ESP_ERR_NOT_FINISHED : ESP_OK;
        mosaico_voice_uplink_result_t r = mosaico_voice_uplink_send_realtime(owner, 0, FRAME);
        assert(r.pressure_limit == (i == 14)); /* Eight failures in rolling window. */
        now += 60000;
    }
    reset(owner); send_error = ESP_ERR_NOT_FINISHED;
    for (unsigned i = 0; i < 8; i++) {
        mosaico_voice_uplink_result_t r = mosaico_voice_uplink_send_realtime(owner, 0, FRAME);
        assert(r.pressure_limit == (i == 7));
    }
    reset(owner); send_error = ESP_ERR_TIMEOUT;
    mosaico_voice_uplink_result_t r = mosaico_voice_uplink_send_realtime(owner, 0, FRAME);
    assert(r.action == MOSAICO_UPLINK_FAILED && !r.pressure_limit && calls == 1);
}
static void test_realtime_media(mosaico_voice_uplink_t *owner)
{
    reset(owner); mosaico_voice_uplink_promote(owner); pcm.cursor = FRAME * 2;
    uint32_t read = 0;
    assert(mosaico_voice_uplink_prepare_realtime(owner, &read) == MOSAICO_UPLINK_ADVANCED);
    assert(mosaico_voice_uplink_send_realtime(owner, read, 123).action == MOSAICO_UPLINK_ADVANCED);
    for (unsigned i = 123; i < FRAME; i++) assert(encoded_pcm[i] == 0);
    assert(encoded_pcm[122] == 123);
    mosaico_voice_uplink_advance_realtime(owner);
    assert(mosaico_voice_uplink_prepare_realtime(owner, &read) == MOSAICO_UPLINK_WAIT);
    now += 60000;
    assert(mosaico_voice_uplink_prepare_realtime(owner, &read) == MOSAICO_UPLINK_ADVANCED);
    mosaico_voice_uplink_result_t muted = mosaico_voice_uplink_send_realtime(owner, read, 0);
    assert(muted.action == MOSAICO_UPLINK_ADVANCED && !muted.live_audio);
    for (unsigned i = 0; i < FRAME; i++) assert(encoded_pcm[i] == 0);
    assert(mosaico_voice_uplink_stats(owner, true).guarded == 2);
    assert(mosaico_voice_uplink_send_realtime(owner, read, FRAME + 1).action == MOSAICO_UPLINK_FAILED);
    assert(calls == 2);
}
int main(void)
{
    mosaico_voice_uplink_t *owner = NULL;
    fail_allocation = true;
    assert(mosaico_voice_uplink_create(&pcm, &codec, send_frame, &calls, &owner) == ESP_ERR_NO_MEM);
    assert(owner == NULL && allocations == 0);
    fail_allocation = false;
    fail_psram = true;
    assert(mosaico_voice_uplink_create(&pcm, &codec, send_frame, &calls, &owner) == ESP_ERR_NO_MEM);
    assert(owner == NULL && allocations == 0);
    fail_psram = false;
    assert(mosaico_voice_uplink_create(NULL, &codec, send_frame, &calls, &owner) == ESP_ERR_INVALID_ARG);
    assert(mosaico_voice_uplink_create(&pcm, &codec, send_frame, &calls, &owner) == ESP_OK);
    assert(psram_allocations == 1 && allocations == 2);
    test_pacing(owner);
    test_manual_boundaries(owner);
    test_sequence_boundaries(owner);
    test_pressure(owner);
    test_realtime_media(owner);
    test_silent_return_route_primer(owner);
    mosaico_voice_uplink_destroy(owner);
    mosaico_voice_uplink_destroy(NULL);
    assert(allocations == 0);
    puts("uplink production boundary tests passed");
    return 0;
}
