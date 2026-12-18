/* Behavioral test of the real components/mosaico_board/src/board_voice.c for
 * the lock-key hands-free turn. A product may allow manual turns and deny the
 * wake word: the hold must then open a turn and a conversation under the
 * manual permission, survive the runtime's policy refreshes (it republishes
 * both permissions after every product and voice event), and never arm the
 * keyword detector.
 *
 * ESP-IDF, FreeRTOS, the XiaoZhi voice owner, the wake pipeline and the audio
 * and network services are stubbed at the module boundary. The stubs record
 * what board_voice publishes: the two wake-pipeline gates, the voice-owner
 * arms and cancellations, and the status posted to the UI. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board_internal.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "mosaico_voice.h"
#include "mosaico_wake.h"

#define SECOND_US 1000000LL
#define REALTIME_FOLLOWUP_TOKEN 77u

static struct {
    /* What the stubs report to board_voice. */
    int64_t now_us;
    bool voice_ready;
    bool online;
    bool capture_available;
    uint32_t tts_generation;
    /* What board_voice published. */
    bool wake_gate;            /* mosaico_wake_set_voice_ready() */
    bool manual_gate;          /* mosaico_wake_set_manual_turn_ready() */
    bool speech_barge_gate;    /* mosaico_wake_set_speech_barge_allowed() */
    unsigned wake_gate_opened; /* times WakeNet was published open */
    unsigned wake_arms;
    unsigned barge_arms;
    unsigned voice_cancels;
    unsigned wake_cancels;
    unsigned ptt_starts;
    unsigned prompt_calls;
    unsigned ptt_stops;
    unsigned realtime_followup_arms;
    unsigned realtime_followup_begins;
    unsigned realtime_followup_expires;
    unsigned followup_waits;
    unsigned followup_cancels;
    unsigned followup_idle_finishes;
    uint32_t followup_generation;
    mosaico_rt_voice_status_t last_post;
    mosaico_voice_status_cb_t status_changed;
    void *status_context;
} T;

static StaticSemaphore_t *s_turn_mutex;

/* ── FreeRTOS and ESP-IDF ─────────────────────────────────────────────── */

SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *storage)
{
    storage->held = false;
    s_turn_mutex = storage;
    return storage;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks)
{
    (void)ticks;
    assert(semaphore != NULL && !semaphore->held);
    semaphore->held = true;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    assert(semaphore != NULL && semaphore->held);
    semaphore->held = false;
    return pdTRUE;
}

int64_t esp_timer_get_time(void) { return T.now_us; }

const char *esp_err_to_name(esp_err_t code)
{
    (void)code;
    return "stubbed error";
}

/* ── Board services ───────────────────────────────────────────────────── */

void board_post_voice(mosaico_rt_voice_status_t status, const char *detail)
{
    (void)detail;
    T.last_post = status;
}

bool board_audio_capture_available(void) { return T.capture_available; }
void board_audio_barge_in(void) {}
board_audio_playback_epoch_t board_audio_prepare_response(void)
{
    return BOARD_AUDIO_PLAYBACK_EPOCH_ALLOWED;
}
bool board_audio_playback_epoch_is_current(board_audio_playback_epoch_t epoch)
{
    (void)epoch;
    return false;
}
bool board_audio_cancel_playback_epoch(board_audio_playback_epoch_t epoch)
{
    (void)epoch;
    return true;
}
void board_audio_schedule_product_effect_reference_tail(uint64_t token)
{
    (void)token;
}
void board_audio_cancel_product_effect_reference_tail(void) {}
bool board_audio_ptt_start(void)
{
    T.ptt_starts++;
    return true;
}
void board_audio_ptt_stop(void) { T.ptt_stops++; }
esp_err_t board_audio_play_mono_admitted(
        const int16_t *samples, size_t sample_count,
        uint32_t sample_rate_hz, board_audio_playback_epoch_t epoch)
{
    (void)samples;
    (void)sample_count;
    (void)sample_rate_hz;
    (void)epoch;
    return ESP_OK;
}
esp_codec_dev_handle_t board_audio_speaker(void) { return NULL; }

bool board_network_is_online(void) { return T.online; }
void board_network_set_realtime(bool enabled) { (void)enabled; }
void board_network_reassociate(const char *why) { (void)why; }

bool board_product_audio_service_init(void) { return true; }
bool board_product_audio_stream_is_open(void) { return false; }
void board_product_audio_focus_changed(bool available) { (void)available; }
bool board_product_audio_period_is_current(uint32_t lifecycle_epoch,
                                           uint32_t focus_epoch)
{
    (void)lifecycle_epoch;
    (void)focus_epoch;
    return false;
}
bool board_product_audio_shutdown(void) { return true; }

/* ── XiaoZhi voice owner ──────────────────────────────────────────────── */

esp_err_t mosaico_voice_init(const mosaico_voice_config_t *config)
{
    T.status_changed = config->status_changed;
    T.status_context = config->ctx;
    return ESP_OK;
}
void mosaico_voice_network_changed(bool online) { (void)online; }
bool mosaico_voice_prompt(const char *text) {
    assert(text != NULL && text[0] != '\0');
    T.prompt_calls++;
    return true;
}

void mosaico_voice_ptt_arm(void) {}
void mosaico_voice_wake_arm(void) { T.wake_arms++; }
void mosaico_voice_barge_arm(void) { T.barge_arms++; }
void mosaico_voice_followup_arm(void) {}
uint32_t mosaico_voice_realtime_barge_begin(void) { return 41u; }
bool mosaico_voice_realtime_barge_end(uint32_t request_id)
{
    (void)request_id;
    return true;
}
void mosaico_voice_realtime_barge_cancel(uint32_t request_id)
{
    (void)request_id;
}
uint32_t mosaico_voice_realtime_followup_arm(void)
{
    T.realtime_followup_arms++;
    return REALTIME_FOLLOWUP_TOKEN;
}
uint32_t mosaico_voice_realtime_followup_begin(uint32_t token)
{
    assert(token == REALTIME_FOLLOWUP_TOKEN);
    T.realtime_followup_begins++;
    return token + 1000u;
}
bool mosaico_voice_realtime_followup_expire(uint32_t token)
{
    assert(token == REALTIME_FOLLOWUP_TOKEN);
    T.realtime_followup_expires++;
    return true;
}
void mosaico_voice_ptt_disarm(void) {}
void mosaico_voice_cancel_turn(void)
{
    /* Like the owner, a cancel closes readiness until READY is republished. */
    T.voice_cancels++;
    T.voice_ready = false;
}
uint32_t mosaico_voice_session_end_seq(void) { return 0; }
esp_err_t mosaico_voice_shutdown(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return ESP_OK;
}
bool mosaico_voice_is_ready(void) { return T.voice_ready; }
uint32_t mosaico_voice_active_tts_generation(void) { return T.tts_generation; }
uint32_t mosaico_voice_stack_min_free_bytes(void) { return 0; }

/* ── Wake pipeline ────────────────────────────────────────────────────── */

void mosaico_wake_set_voice_ready(bool ready)
{
    T.wake_gate = ready;
    if (ready) T.wake_gate_opened++;
}
void mosaico_wake_set_manual_turn_ready(bool ready) { T.manual_gate = ready; }
void mosaico_wake_set_speech_barge_allowed(bool allowed)
{
    T.speech_barge_gate = allowed;
}
void mosaico_wake_allow_rearm(void) {}
void mosaico_wake_cancel_turn(void) { T.wake_cancels++; }
bool mosaico_wake_followup_arm_until(uint32_t generation,
                                     uint32_t timeout_ms,
                                     int64_t hard_deadline_us)
{
    (void)timeout_ms;
    (void)hard_deadline_us;
    T.followup_waits++;
    T.followup_generation = generation;
    return true;
}
void mosaico_wake_followup_cancel(uint32_t generation)
{
    (void)generation;
    T.followup_cancels++;
}
bool mosaico_wake_followup_finish_idle(uint32_t generation)
{
    assert(generation == T.followup_generation);
    T.followup_idle_finishes++;
    return true;
}
void mosaico_wake_set_playback_reference_active(bool active) { (void)active; }
const char *mosaico_wake_phrase(void) { return "wake phrase"; }

/* ── Scenario helpers ─────────────────────────────────────────────────── */

static void assert_unlocked(void)
{
    assert(s_turn_mutex == NULL || !s_turn_mutex->held);
}

static void voice_status(mosaico_voice_status_t status)
{
    if (status == MOSAICO_VOICE_STATUS_READY) T.voice_ready = true;
    assert(T.status_changed != NULL);
    T.status_changed(status, NULL, T.status_context);
    assert_unlocked();
}

/* mosaico_rt_refresh_voice_policy() while voice processing stays allowed. */
static void refresh_policy(bool wake_allowed, bool manual_allowed)
{
    board_voice_set_wake_allowed(wake_allowed);
    board_voice_set_manual_allowed(manual_allowed);
    assert_unlocked();
}

static void boot(bool wake_allowed, bool manual_allowed)
{
    /* Retire the previous scenario's instance; the board keeps its mutex and
     * the atomic policy across a shutdown, as on the device. */
    (void)board_voice_shutdown(0);
    assert_unlocked();
    memset(&T, 0, sizeof T);
    T.now_us = 5 * SECOND_US;
    T.online = true;
    T.capture_available = true;
    T.tts_generation = 9u;
    T.wake_gate = true;
    T.manual_gate = true;

    /* The runtime publishes the product policy before the voice owner has
     * started. Both gates stay closed until initialization applies it. */
    refresh_policy(wake_allowed, manual_allowed);
    assert(!T.wake_gate && !T.manual_gate);
    assert(board_voice_init(NULL, MOSAICO_BOARD_AI_PROVIDER_XIAOZHI));
    assert_unlocked();
    voice_status(MOSAICO_VOICE_STATUS_READY);
}

/* Lock-key turn, reply and drain up to the armed realtime follow-up. The
 * runtime refreshes the policy after each status it forwards to the product. */
static void lock_key_conversation_to_followup(bool wake_allowed)
{
    assert(board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL));
    assert_unlocked();
    refresh_policy(wake_allowed, true);
    voice_status(MOSAICO_VOICE_STATUS_LISTENING);
    refresh_policy(wake_allowed, true);
    board_voice_wake_stop();          /* local VAD endpoint */
    assert_unlocked();
    voice_status(MOSAICO_VOICE_STATUS_PROCESSING);
    refresh_policy(wake_allowed, true);
    voice_status(MOSAICO_VOICE_STATUS_SPEAKING);
    refresh_policy(wake_allowed, true);
    T.now_us += 4 * SECOND_US;
    voice_status(MOSAICO_VOICE_STATUS_LISTENING);   /* drained reply */
    refresh_policy(wake_allowed, true);
    assert(T.realtime_followup_arms == 1 && T.followup_waits == 1);
    assert(T.voice_cancels == 0 && T.wake_cancels == 0);
}

/* ── Scenarios ────────────────────────────────────────────────────────── */

static void test_lock_key_turn_is_served_while_the_wake_word_is_denied(void)
{
    boot(false, true);
    /* XiaoZhi is ready: the lock-key gate opens and WakeNet stays off. */
    assert(T.manual_gate);
    assert(!T.wake_gate && !T.speech_barge_gate);
    assert(!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_KEYWORD));
    assert(!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE));
    assert(T.wake_arms == 0 && T.barge_arms == 0 && T.ptt_starts == 0);

    /* The wake pipeline serves the held request as MOSAICO_WAKE_EVENT_MANUAL_TURN. */
    assert(board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL));
    assert_unlocked();
    assert(T.wake_arms == 1 && T.ptt_starts == 1);
    assert(T.last_post == MOSAICO_RT_VOICE_WAKE);
    assert(!T.wake_gate && !T.manual_gate);   /* the capture owns the turn */

    /* The WAKE status reaches the product and the runtime republishes a
     * denied wake word. That must not cancel the lock-key turn. */
    refresh_policy(false, true);
    voice_status(MOSAICO_VOICE_STATUS_LISTENING);
    refresh_policy(false, true);
    assert(T.voice_cancels == 0 && T.wake_cancels == 0 && T.ptt_stops == 0);
    assert(T.last_post == MOSAICO_RT_VOICE_LISTENING);

    board_voice_wake_stop();
    assert_unlocked();
    assert(T.ptt_stops == 1);
    voice_status(MOSAICO_VOICE_STATUS_PROCESSING);
    refresh_policy(false, true);
    assert(!T.wake_gate && !T.manual_gate);
    voice_status(MOSAICO_VOICE_STATUS_SPEAKING);
    refresh_policy(false, true);
    /* During the reply only the lock-key gate reopens, as it does for a
     * product that allows the wake word; the keyword and speech detectors
     * stay closed. */
    assert(T.manual_gate);
    assert(!T.wake_gate && !T.speech_barge_gate);

    /* The drained reply keeps the realtime lease: the conversation's
     * follow-up is armed under the manual permission. */
    T.now_us += 4 * SECOND_US;
    voice_status(MOSAICO_VOICE_STATUS_LISTENING);
    assert(T.realtime_followup_arms == 1 && T.followup_waits == 1);
    assert(T.voice_cancels == 0);
    refresh_policy(false, true);
    assert(T.realtime_followup_expires == 0 && T.followup_cancels == 0);

    /* The follow-up utterance reuses the same lease. */
    T.now_us += SECOND_US;
    board_voice_followup_speech(T.followup_generation);
    assert_unlocked();
    assert(T.realtime_followup_begins == 1);
    refresh_policy(false, true);
    assert(T.voice_cancels == 0 && T.wake_cancels == 0);
    assert(T.wake_gate_opened == 0);
}

static void test_manual_revocation_ends_the_lock_key_conversation(void)
{
    /* Revoked during the initial capture. */
    boot(false, true);
    assert(board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL));
    refresh_policy(false, false);
    assert(T.voice_cancels == 1);
    assert(T.wake_cancels == 1 && T.ptt_stops == 1);
    assert(T.last_post == MOSAICO_RT_VOICE_READY);
    assert(!T.manual_gate && !T.wake_gate);
    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(!T.manual_gate && !T.wake_gate);
    assert(!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL));

    /* Revoked while the conversation waits for its follow-up. */
    boot(false, true);
    lock_key_conversation_to_followup(false);
    refresh_policy(false, false);
    assert(T.voice_cancels == 1);
    assert(T.realtime_followup_expires == 1 && T.followup_cancels == 1);
    assert(T.last_post == MOSAICO_RT_VOICE_READY);
    assert(!T.manual_gate && !T.wake_gate);
}

static void test_wake_revocation_ends_only_wake_word_conversations(void)
{
    boot(true, true);
    assert(T.wake_gate && T.manual_gate && !T.speech_barge_gate);

    /* A lock-key conversation keeps running when the wake word is revoked. */
    lock_key_conversation_to_followup(true);
    refresh_policy(false, true);
    assert(T.voice_cancels == 0 && T.realtime_followup_expires == 0);
    board_voice_cancel_turn();        /* the user taps End */
    assert_unlocked();
    assert(T.voice_cancels == 1);
    assert(!T.manual_gate && !T.wake_gate);   /* closed until READY */

    /* A later wake-word conversation is governed by the wake word again. */
    refresh_policy(true, true);
    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(T.wake_gate && T.manual_gate);
    assert(board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_KEYWORD));
    assert(T.wake_arms == 2);
    refresh_policy(false, true);
    assert(T.voice_cancels == 2 && T.wake_cancels == 1);
    assert(T.last_post == MOSAICO_RT_VOICE_READY);
    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(!T.wake_gate && T.manual_gate);
}

static void test_manual_denial_refuses_the_lock_key_turn(void)
{
    boot(true, false);
    assert(T.wake_gate && !T.manual_gate);
    assert(!board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL));
    assert(T.wake_arms == 0 && T.ptt_starts == 0);

    assert(board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_KEYWORD));
    assert(T.wake_arms == 1);
    refresh_policy(true, false);
    assert(T.voice_cancels == 0 && T.wake_cancels == 0);
}

static void test_gates_match_when_both_permissions_allow(void)
{
    boot(true, true);
    assert(T.wake_gate && T.manual_gate && !T.speech_barge_gate);
    assert(board_voice_wake_start(BOARD_VOICE_WAKE_ORIGIN_MANUAL));
    assert(!T.wake_gate && !T.manual_gate);
    voice_status(MOSAICO_VOICE_STATUS_LISTENING);
    board_voice_wake_stop();
    voice_status(MOSAICO_VOICE_STATUS_PROCESSING);
    assert(!T.wake_gate && !T.manual_gate && !T.speech_barge_gate);
    voice_status(MOSAICO_VOICE_STATUS_SPEAKING);
    assert(T.wake_gate && T.manual_gate && T.speech_barge_gate);
}

static void test_offline_and_cancel_close_the_lock_key_gate(void)
{
    boot(false, true);
    assert(T.manual_gate);
    board_voice_network_changed(false);
    assert_unlocked();
    assert(!T.manual_gate && !T.wake_gate);

    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(T.manual_gate);
    board_voice_cancel_turn();
    assert_unlocked();
    assert(!T.manual_gate && !T.wake_gate);
    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(T.manual_gate && !T.wake_gate);
}

static void test_text_prompt_admission_and_ready_release(void)
{
    boot(false, true);
    assert(mosaico_board_voice_prompt("hello") == ESP_ERR_INVALID_STATE);
    assert(T.prompt_calls == 0);
    boot(true, true);
    assert(mosaico_board_voice_prompt(NULL) == ESP_ERR_INVALID_ARG);
    assert(mosaico_board_voice_prompt("") == ESP_ERR_INVALID_ARG);
    assert(mosaico_board_voice_prompt("hello") == ESP_OK);
    assert(T.prompt_calls == 1);
    assert(T.last_post == MOSAICO_RT_VOICE_PROMPT);
    assert(mosaico_board_voice_prompt("duplicate") == ESP_ERR_INVALID_STATE);
    assert(T.prompt_calls == 1);
    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(mosaico_board_voice_prompt("next") == ESP_OK);
    assert(T.prompt_calls == 2);
    assert(T.last_post == MOSAICO_RT_VOICE_PROMPT);
    board_voice_cancel_turn();
    assert_unlocked();
}

static void test_due_prompt_requests_only_idle_followup_retirement(void)
{
    boot(true, true);
    lock_key_conversation_to_followup(true);
    assert(mosaico_board_voice_prompt("due") == ESP_ERR_INVALID_STATE);
    assert(T.followup_idle_finishes == 1 && T.prompt_calls == 0);
    assert(T.voice_cancels == 0 && T.realtime_followup_expires == 0);
    board_voice_followup_timeout(T.followup_generation);
    voice_status(MOSAICO_VOICE_STATUS_READY);
    assert(mosaico_board_voice_prompt("due") == ESP_OK);
    assert(T.prompt_calls == 1);

    boot(true, true);
    lock_key_conversation_to_followup(true);
    board_voice_followup_speech(T.followup_generation);
    assert(mosaico_board_voice_prompt("due") == ESP_ERR_INVALID_STATE);
    assert(T.followup_idle_finishes == 0 && T.prompt_calls == 0);
    assert(T.voice_cancels == 0 && T.realtime_followup_expires == 0);
    board_voice_cancel_turn();
}

int main(void)
{
    test_text_prompt_admission_and_ready_release();
    test_due_prompt_requests_only_idle_followup_retirement();
    test_lock_key_turn_is_served_while_the_wake_word_is_denied();
    test_manual_revocation_ends_the_lock_key_conversation();
    test_wake_revocation_ends_only_wake_word_conversations();
    test_manual_denial_refuses_the_lock_key_turn();
    test_gates_match_when_both_permissions_allow();
    test_offline_and_cancel_close_the_lock_key_gate();
    puts("board voice manual turn tests passed");
    return 0;
}
