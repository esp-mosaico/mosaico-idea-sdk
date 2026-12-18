/* Owns: the single voice turn arbiter, the wake and manual policy and the
 * follow-up tokens.
 * Tested by: board_voice_manual_turn (compiles it), board_source_contracts,
 * voice_source_contracts, voice_realtime_followup_state; hardware. */
/**
 * The board's single voice turn arbiter.
 *
 * One owner (s_turn_owner) holds the microphone and the codec at a time:
 * a physical PTT, a wake-word or lock-key hands-free capture, a same-lease
 * realtime barge or follow-up, a pending passive follow-up, or product
 * audio. Every transition takes the turn mutex and then republishes the
 * wake pipeline's gates (update_wake_gate_locked()) and the product audio
 * focus. A hands-free conversation (s_conversation) is governed by the
 * product permission of the source that opened it, and a follow-up token
 * binds the local detector to the exact realtime lease or conversation
 * generation it was armed for.
 */
#include "board_voice_media.h"
#include "board_voice_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "mosaico_voice.h"
#include "mosaico_wake.h"

static const char *TAG = "board_voice";

_Atomic board_voice_turn_owner_t s_turn_owner;
static _Atomic bool s_product_wake_allowed = true;
/* The product's manual (lock-key) permission. Like the wake-word permission it
 * starts open and the runtime publishes both before a turn can exist. */
static _Atomic bool s_product_manual_allowed = true;
_Atomic bool s_turn_lock_ready;
bool s_voice_turn_busy;
/* Wake-word replacement is safe only after response audio has started. A
 * detection while the server is still processing would discard the pending
 * request before it can produce a transcript or reply. */
bool s_wake_barge_allowed;
bool s_physical_replaced_automatic;
board_voice_conversation_t s_conversation;
/* The source that opened the current hands-free conversation. Its product
 * permission, not the detector's, governs the conversation's turns and
 * follow-ups: revoking the wake word leaves a lock-key conversation running. */
board_voice_wake_origin_t s_handsfree_origin;
/* A server response is in flight (PROCESSING/SPEAKING). This remains atomic
 * because the UI-cue path reads it without owning the turn mutex. */
_Atomic bool s_voice_response_active;
uint32_t s_realtime_barge_request_id;
/* Opaque voice-core qualification token for a post-TTS follow-up that keeps
 * the existing realtime audio lease. The board turn owner intentionally stays
 * NONE until local VAD consumes this token and returns an admission ID. */
uint32_t s_realtime_followup_token;
/* Set only after the voice core accepts an exact-token expiry publication.
 * Until its owner reconciles that mailbox, a later TTS START must not acquire
 * a board playback epoch. */
bool s_realtime_followup_expiry_pending;

static void expire_realtime_followup_locked(uint32_t token)
{
    if (token == 0 || s_realtime_followup_token != token) return;

    /* Clear the board publication first. A delayed detector callback must fail
     * its token+conversation check even if the voice-core expiration loses to
     * a simultaneous transport-generation boundary. */
    s_realtime_followup_token = 0;
    (void)mosaico_voice_realtime_followup_expire(token);
}

static bool try_expire_realtime_followup_locked(uint32_t token)
{
    if (token == 0 || s_realtime_followup_token != token) return false;
    if (!mosaico_voice_realtime_followup_expire(token)) return false;

    /* The core accepted this exact boundary. A delayed detector callback is
     * serialized by the board lock and will observe the cleared publication. */
    s_realtime_followup_token = 0;
    return true;
}

bool replace_armed_realtime_followup_locked(void)
{
    const uint32_t token = s_realtime_followup_token;
    if (token == 0) return false;

    const uint32_t generation = s_conversation.generation;
    const bool armed =
            s_conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP;
    expire_realtime_followup_locked(token);
    if (!armed) {
        ESP_LOGE(TAG,
                 "realtime follow-up token without armed conversation token=%u state=%u",
                 (unsigned)token, (unsigned)s_conversation.state);
        return false;
    }

    /* Replacement owns the still-open realtime lease. Retire only the exact
     * detector generation, then return the logical conversation to RESPONSE.
     * Keep both generation and hard_deadline_us: delayed callbacks must fail
     * the state fence, while the replacement response remains bounded by the
     * original hands-free session deadline. */
    mosaico_wake_followup_cancel(generation);
    s_conversation.state = BOARD_VOICE_CONVERSATION_RESPONSE;
    s_conversation.spoken_response = false;
    ESP_LOGI(TAG,
             "same-lease follow-up replaced generation=%u token=%u",
             (unsigned)generation, (unsigned)token);
    return true;
}

void cancel_conversation_locked(void)
{
    const uint32_t realtime_followup_token = s_realtime_followup_token;
    if (realtime_followup_token != 0) {
        expire_realtime_followup_locked(realtime_followup_token);
    }
    if (!board_voice_conversation_active(&s_conversation)) return;
    if (s_conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP) {
        mosaico_wake_followup_cancel(s_conversation.generation);
    }
    board_voice_conversation_cancel(&s_conversation);
}

bool voice_service_ready_locked(void)
{
    return atomic_load_explicit(&s_turn_lock_ready, memory_order_acquire);
}

static bool wake_origin_allowed(board_voice_wake_origin_t origin)
{
    return board_voice_wake_origin_allowed(
            origin,
            atomic_load_explicit(&s_product_wake_allowed,
                                 memory_order_acquire),
            atomic_load_explicit(&s_product_manual_allowed,
                                 memory_order_acquire));
}

static bool handsfree_allowed_locked(void)
{
    return wake_origin_allowed(s_handsfree_origin);
}

static const char *wake_origin_name(board_voice_wake_origin_t origin)
{
    switch (origin) {
    case BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE:
        return "speech barge";
    case BOARD_VOICE_WAKE_ORIGIN_MANUAL:
        return "lock-key turn";
    case BOARD_VOICE_WAKE_ORIGIN_KEYWORD:
    default:
        return "wake";
    }
}

bool turn_owner_is_product_audio(board_voice_turn_owner_t owner)
{
    return owner == BOARD_VOICE_TURN_PRODUCT_EFFECT ||
           owner == BOARD_VOICE_TURN_PRODUCT_STREAM;
}

static bool turn_owner_blocks_wake(board_voice_turn_owner_t owner)
{
    return owner != BOARD_VOICE_TURN_NONE &&
           !turn_owner_is_product_audio(owner);
}

void update_product_audio_focus_locked(void)
{
    board_voice_turn_owner_t owner = atomic_load_explicit(
            &s_turn_owner, memory_order_acquire);
    bool available = atomic_load_explicit(&s_turn_lock_ready,
                                          memory_order_acquire) &&
                     !s_voice_turn_busy &&
                     (owner == BOARD_VOICE_TURN_NONE ||
                      owner == BOARD_VOICE_TURN_PRODUCT_STREAM);
    if (!available) {
        /* The turn mutex binds cancellation to the exact product-stream
         * admission before a delayed worker can observe or replace it. */
        (void)cancel_product_stream_admission_locked();
    }
    board_product_audio_focus_changed(available);
}

void update_wake_gate_locked(bool voice_ready)
{
    board_voice_turn_owner_t owner = atomic_load_explicit(
            &s_turn_owner, memory_order_acquire);
    /* WakeNet follows the wake-word permission and the lock-key gate the
     * manual one, so a product that denies the wake word keeps the keyword
     * detector off and can still serve the hands-free hold. */
    const board_voice_wake_gates_t gates = board_voice_wake_gates(
            voice_ready, s_voice_turn_busy, s_wake_barge_allowed,
            voice_service_ready_locked(), turn_owner_blocks_wake(owner),
            atomic_load_explicit(&s_product_wake_allowed,
                                 memory_order_acquire),
            atomic_load_explicit(&s_product_manual_allowed,
                                 memory_order_acquire));
    mosaico_wake_set_speech_barge_allowed(gates.speech_barge);
    mosaico_wake_set_voice_ready(gates.wake);
    mosaico_wake_set_manual_turn_ready(gates.manual);
    /* Close the load/store race with a product-policy or turn-owner change.
     * A concurrent disabling path also writes false after publishing state. */
    if (gates.wake || gates.manual) {
        const bool shared_closed =
                !voice_service_ready_locked() ||
                turn_owner_blocks_wake(atomic_load_explicit(
                        &s_turn_owner, memory_order_acquire));
        if (gates.wake &&
            (shared_closed ||
             !atomic_load_explicit(&s_product_wake_allowed,
                                   memory_order_acquire))) {
            mosaico_wake_set_voice_ready(false);
        }
        if (gates.manual &&
            (shared_closed ||
             !atomic_load_explicit(&s_product_manual_allowed,
                                   memory_order_acquire))) {
            mosaico_wake_set_manual_turn_ready(false);
        }
    }
}

static void settle_local_voice_locked(bool post_status,
                                      mosaico_rt_voice_status_t status,
                                      const char *detail)
{
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
    atomic_store(&s_wake_started_ms, 0);
#endif
    s_voice_turn_busy = false;
    s_wake_barge_allowed = false;
    atomic_store_explicit(&s_voice_response_active, false,
                          memory_order_release);
    set_playback_reference(BOARD_PLAYBACK_REFERENCE_VOICE, false);
    board_network_set_realtime(false);
    update_product_audio_focus_locked();
    update_wake_gate_locked(mosaico_voice_is_ready());
    if (post_status) {
        board_post_voice(status, detail);
    }
}

/* Apply a product policy change to hands-free ownership. A conversation is
 * governed by the permission of the source that opened it, so revoking the
 * wake word ends a wake-word conversation but leaves a lock-key one running,
 * and revoking manual turns does the reverse. The runtime republishes both
 * permissions after every product and voice event, so this is idempotent. */
static void apply_voice_policy_locked(void)
{
    const bool allowed = handsfree_allowed_locked();
    const board_voice_turn_owner_t owner = atomic_load_explicit(
            &s_turn_owner, memory_order_acquire);
    const bool realtime_followup_pending =
            s_realtime_followup_token != 0;
    const bool ended_automatic = !allowed &&
            (owner == BOARD_VOICE_TURN_WAKE_ACTIVE ||
             owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE ||
             owner == BOARD_VOICE_TURN_PROMPT_ACTIVE ||
             owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING ||
             realtime_followup_pending);
    if (!allowed &&
            (owner == BOARD_VOICE_TURN_WAKE_ACTIVE ||
             owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE ||
             owner == BOARD_VOICE_TURN_PROMPT_ACTIVE ||
             realtime_followup_pending)) {
        /* Policy revocation is not a natural speech endpoint. Cancel the
         * cloud turn before board_audio publishes its unmatched STOP. A
         * same-lease barge must also retire the cloud wait, not merely close
         * its local PCM admission window. */
        ESP_LOGI(TAG, "%s turn cancelled: voice policy revoked",
                 s_handsfree_origin == BOARD_VOICE_WAKE_ORIGIN_MANUAL
                         ? "lock-key" : "wake");
        mosaico_voice_cancel_turn();
    }
    if (ended_automatic) {
        release_turn_locked(true);
        board_network_set_realtime(false);
    }
    if (!allowed) cancel_conversation_locked();
    update_wake_gate_locked(mosaico_voice_is_ready());
    if (ended_automatic) {
        /* A cloud READY can be deduplicated when policy revokes a capture
         * before the owner has left its previous READY state. Publish the
         * terminal state explicitly for both capture and passive wait. */
        settle_local_voice_locked(true, MOSAICO_RT_VOICE_READY, NULL);
    }
}

void board_voice_set_wake_allowed(bool allowed)
{
    atomic_store_explicit(&s_product_wake_allowed, allowed,
                          memory_order_release);
    /* Runtime initialization publishes policy before the voice owner creates
     * its mutex. Keep WakeNet closed in that pre-init interval; board_voice_init
     * will retain the atomic policy and status_changed() applies it once the
     * transport becomes ready. */
    if (!atomic_load_explicit(&s_turn_lock_ready, memory_order_acquire)) {
        mosaico_wake_set_voice_ready(false);
        return;
    }

    if (!allowed) {
        /* Close detection before waiting for a wake callback that may already
         * own the turn mutex. Once this function returns, the mutex also proves
         * that a turn admitted just before revocation has been canceled. */
        mosaico_wake_set_voice_ready(false);
    }

    if (!turn_lock_take()) {
        return;
    }
    apply_voice_policy_locked();
    turn_lock_give();
}

void board_voice_set_manual_allowed(bool allowed)
{
    atomic_store_explicit(&s_product_manual_allowed, allowed,
                          memory_order_release);
    /* The same pre-init rule as the wake-word policy: keep the lock-key gate
     * closed until board_voice_init() publishes it from the retained policy. */
    if (!atomic_load_explicit(&s_turn_lock_ready, memory_order_acquire)) {
        mosaico_wake_set_manual_turn_ready(false);
        return;
    }

    if (!allowed) {
        /* Close admission before waiting for a callback that may already own
         * the turn mutex; the mutex then proves that a lock-key turn admitted
         * just before revocation has been canceled. */
        mosaico_wake_set_manual_turn_ready(false);
    }

    if (!turn_lock_take()) {
        return;
    }
    apply_voice_policy_locked();
    turn_lock_give();
}

void release_turn_locked(bool cancel_automatic)
{
    switch (atomic_load_explicit(&s_turn_owner, memory_order_acquire)) {
    case BOARD_VOICE_TURN_WAKE_ACTIVE:
        if (cancel_automatic) {
            mosaico_wake_cancel_turn();
        }
        board_audio_ptt_stop();
        break;
    case BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE:
        if (cancel_automatic) {
            mosaico_wake_cancel_turn();
        }
        mosaico_voice_realtime_barge_cancel(
                s_realtime_barge_request_id);
        s_realtime_barge_request_id = 0;
        break;
    case BOARD_VOICE_TURN_FOLLOWUP_PENDING:
        cancel_conversation_locked();
        break;
    case BOARD_VOICE_TURN_PROMPT_ACTIVE:
        break;
    case BOARD_VOICE_TURN_PHYSICAL_ACTIVE:
        board_audio_ptt_stop();
        break;
    case BOARD_VOICE_TURN_PHYSICAL_ARMED:
        mosaico_voice_ptt_disarm();
        break;
    case BOARD_VOICE_TURN_PRODUCT_EFFECT:
        board_voice_playback_claim_invalidate(&s_playback_claim);
        board_audio_barge_in();
        /* Keep AEC enabled until the already-queued DMA tail has drained. This
         * also prevents a WakeNet fetch that observed the previous ready=true
         * from racing with a new reference=false publication. Only shutdown
         * cancels and clears this reference immediately. */
        schedule_product_effect_reference_tail_locked();
        break;
    case BOARD_VOICE_TURN_PRODUCT_STREAM:
        board_voice_playback_claim_invalidate(&s_playback_claim);
        (void)cancel_product_stream_admission_locked();
        break;
    case BOARD_VOICE_TURN_NONE:
    default:
        break;
    }
    s_turn_owner = BOARD_VOICE_TURN_NONE;
    update_product_audio_focus_locked();
}

static void arm_physical_turn_locked(void)
{
    if (s_turn_owner == BOARD_VOICE_TURN_PHYSICAL_ARMED ||
            s_turn_owner == BOARD_VOICE_TURN_PHYSICAL_ACTIVE) {
        return;
    }
    const bool automatic_origin =
            s_turn_owner == BOARD_VOICE_TURN_WAKE_ACTIVE ||
            s_turn_owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE ||
            s_turn_owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING ||
            s_turn_owner == BOARD_VOICE_TURN_PROMPT_ACTIVE ||
            board_voice_conversation_active(&s_conversation);
    if (s_turn_owner == BOARD_VOICE_TURN_WAKE_ACTIVE ||
            s_turn_owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE ||
            s_turn_owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING ||
            s_turn_owner == BOARD_VOICE_TURN_PROMPT_ACTIVE) {
        /* Stop the automatic slot before publishing the manual consent
         * boundary. The board turn lock prevents the AFE callback from
         * starting that old slot again after this point. */
        s_physical_replaced_automatic = automatic_origin;
        if (s_turn_owner == BOARD_VOICE_TURN_PROMPT_ACTIVE) {
            mosaico_voice_cancel_turn();
        }
        release_turn_locked(true);
    } else {
        s_physical_replaced_automatic = automatic_origin;
    }
    cancel_conversation_locked();
    if (turn_owner_is_product_audio(s_turn_owner)) {
        if (s_turn_owner == BOARD_VOICE_TURN_PRODUCT_EFFECT) {
            schedule_product_effect_reference_tail_locked();
        }
        board_voice_playback_claim_invalidate(&s_playback_claim);
    }
    s_wake_barge_allowed = false;
    s_turn_owner = BOARD_VOICE_TURN_PHYSICAL_ARMED;
    update_product_audio_focus_locked();
    update_wake_gate_locked(false);
    board_audio_barge_in();
    mosaico_voice_ptt_arm();
    s_realtime_followup_expiry_pending = false;
}

bool arm_followup_locked(void)
{
    if (!CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE) {
        return false;
    }

    if (!board_voice_conversation_active(&s_conversation) ||
            !voice_service_ready_locked() || !mosaico_voice_is_ready() ||
            !board_network_is_online() ||
            !board_audio_capture_available() ||
            !handsfree_allowed_locked() ||
            s_turn_owner != BOARD_VOICE_TURN_NONE) {
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    const int64_t remaining_us = s_conversation.hard_deadline_us - now_us;
    if (remaining_us < 1000) {
        return false;
    }
    uint32_t followup_timeout_ms = (uint32_t)(remaining_us / 1000);
    if (followup_timeout_ms > CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS) {
        followup_timeout_ms = CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS;
    }

    uint32_t generation = 0;
    if (!board_voice_conversation_arm_followup(
                &s_conversation, now_us, &generation)) {
        return false;
    }

    /* Publish ownership before waking the AFE task. A speech callback may be
     * produced immediately from an already-fetched frame, but it cannot pass
     * this mutex until the pending owner and generation are both visible. */
    s_turn_owner = BOARD_VOICE_TURN_FOLLOWUP_PENDING;
    s_voice_turn_busy = true;
    update_product_audio_focus_locked();
    update_wake_gate_locked(false);
    if (!mosaico_wake_followup_arm_until(
                generation, followup_timeout_ms,
                s_conversation.hard_deadline_us)) {
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        board_voice_conversation_cancel(&s_conversation);
        s_voice_turn_busy = false;
        update_product_audio_focus_locked();
        update_wake_gate_locked(mosaico_voice_is_ready());
        return false;
    }

    board_network_set_realtime(true);
    ESP_LOGI(TAG, "hands-free follow-up armed generation=%u timeout=%u ms",
             (unsigned)generation, (unsigned)followup_timeout_ms);
    return true;
}

board_voice_realtime_followup_arm_result_t
arm_realtime_followup_locked(void)
{
    if (!CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE ||
            !CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE ||
            s_realtime_followup_token != 0 ||
            s_turn_owner != BOARD_VOICE_TURN_NONE ||
            s_conversation.state != BOARD_VOICE_CONVERSATION_RESPONSE ||
            !s_conversation.spoken_response ||
            !voice_service_ready_locked() || !mosaico_voice_is_ready() ||
            !board_network_is_online() ||
            !board_audio_capture_available() ||
            !handsfree_allowed_locked()) {
        return BOARD_VOICE_REALTIME_FOLLOWUP_ARM_LOCAL_FAILURE;
    }

    const int64_t now_us = esp_timer_get_time();
    const int64_t remaining_us = s_conversation.hard_deadline_us - now_us;
    if (remaining_us < 1000) {
        return BOARD_VOICE_REALTIME_FOLLOWUP_ARM_LOCAL_FAILURE;
    }

    uint32_t followup_timeout_ms = (uint32_t)(remaining_us / 1000);
    if (followup_timeout_ms > CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS) {
        followup_timeout_ms = CONFIG_MOSAICO_WAKE_FOLLOWUP_TIMEOUT_MS;
    }

    /* Claim the voice-core boundary before changing the board generation. If
     * the drained response was already replaced, arm() returns zero and the
     * local detector is never opened against an unbound realtime lease. */
    const uint32_t token = mosaico_voice_realtime_followup_arm();
    if (token == 0) {
        /* LISTENING is emitted immediately after the voice owner publishes the
         * drained-response token. Its absence here means an asynchronous START
         * or lease close already superseded that exact boundary; never cancel
         * the newer voice generation from this stale callback. */
        return BOARD_VOICE_REALTIME_FOLLOWUP_ARM_SUPERSEDED;
    }
    s_realtime_followup_token = token;

    uint32_t generation = 0;
    if (!board_voice_conversation_arm_followup(
                &s_conversation, now_us, &generation)) {
        expire_realtime_followup_locked(token);
        return BOARD_VOICE_REALTIME_FOLLOWUP_ARM_LOCAL_FAILURE;
    }

    /* Publish both exact fences before waking the AFE task. The callback may
     * be generated immediately, but it cannot enter this board mutex until
     * token and generation are visible together. */
    s_voice_turn_busy = true;
    update_product_audio_focus_locked();
    update_wake_gate_locked(false);
    if (!mosaico_wake_followup_arm_until(
                generation, followup_timeout_ms,
                s_conversation.hard_deadline_us)) {
        expire_realtime_followup_locked(token);
        board_voice_conversation_cancel(&s_conversation);
        update_product_audio_focus_locked();
        update_wake_gate_locked(false);
        return BOARD_VOICE_REALTIME_FOLLOWUP_ARM_LOCAL_FAILURE;
    }

    board_network_set_realtime(true);
    ESP_LOGI(TAG,
             "same-lease follow-up armed generation=%u token=%u timeout=%u ms",
             (unsigned)generation, (unsigned)token,
             (unsigned)followup_timeout_ms);
    return BOARD_VOICE_REALTIME_FOLLOWUP_ARMED;
}

void board_voice_network_changed(bool online)
{
#if CONFIG_MOSAICO_VOICE_NOTIFY
    if (!online) board_voice_media_cancel();
#endif
    if (!online) {
        mosaico_wake_set_voice_ready(false);
        mosaico_wake_set_manual_turn_ready(false);
    }
    if (!turn_lock_take()) return;
    if (voice_service_ready_locked()) {
        mosaico_voice_network_changed(online);
        const board_voice_turn_owner_t owner = atomic_load_explicit(
                &s_turn_owner, memory_order_acquire);
        if (!online &&
                (owner == BOARD_VOICE_TURN_WAKE_ACTIVE ||
                 owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING ||
                 owner == BOARD_VOICE_TURN_PROMPT_ACTIVE ||
                 s_realtime_followup_token != 0)) {
            release_turn_locked(true);
            cancel_conversation_locked();
            s_physical_replaced_automatic = false;
            settle_local_voice_locked(true, MOSAICO_RT_VOICE_OFFLINE, NULL);
        }
    }
    turn_lock_give();
}

void board_voice_ptt_arm(void)
{
    if (!board_audio_capture_available() || !turn_lock_take()) {
        return;
    }
    if (voice_service_ready_locked() && board_audio_capture_available()) {
        arm_physical_turn_locked();
    }
    turn_lock_give();
}

void board_voice_ptt_disarm(void)
{
    if (!turn_lock_take()) {
        return;
    }
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }
    if (s_turn_owner == BOARD_VOICE_TURN_PHYSICAL_ARMED) {
        const bool settle_automatic = s_physical_replaced_automatic;
        mosaico_voice_ptt_disarm();
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        s_physical_replaced_automatic = false;
        if (settle_automatic) {
            settle_local_voice_locked(true, MOSAICO_RT_VOICE_READY, NULL);
        } else {
            update_product_audio_focus_locked();
            update_wake_gate_locked(mosaico_voice_is_ready());
        }
    } else if (s_turn_owner == BOARD_VOICE_TURN_PHYSICAL_ACTIVE) {
        /* Runtime sends DISARM immediately before STOP on key-up. Preserve the
         * active owner until STOP publishes its release boundary. */
        mosaico_voice_ptt_disarm();
    }
    turn_lock_give();
}

bool board_voice_ptt_start(void)
{
    bool ready = false;
    bool capture_available = false;
    bool start_failed = false;
    if (!turn_lock_take()) {
        return false;
    }
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return false;
    }
    ready = board_network_is_online() && mosaico_voice_is_ready();
    capture_available = board_audio_capture_available();
    if (ready && capture_available) {
        /* Debug injection may request START without a preceding ARM. Preserve
         * that contract while using the same serialized physical owner path. */
        arm_physical_turn_locked();
        if (s_turn_owner == BOARD_VOICE_TURN_PHYSICAL_ACTIVE ||
                board_audio_ptt_start()) {
            s_turn_owner = BOARD_VOICE_TURN_PHYSICAL_ACTIVE;
            s_physical_replaced_automatic = false;
            s_voice_turn_busy = true;
            update_wake_gate_locked(false);
            board_network_set_realtime(true);
            turn_lock_give();
            return true;
        }
        /* A capture-health transition may win board_audio's zero-timeout
         * mutex after this function observed availability. Do not leave the
         * consent arm or WakeNet gate latched when START was not published. */
        release_turn_locked(false);
        update_wake_gate_locked(mosaico_voice_is_ready());
        capture_available = board_audio_capture_available();
        start_failed = true;
    }

    const bool settle_automatic = s_physical_replaced_automatic;
    if (s_turn_owner == BOARD_VOICE_TURN_PHYSICAL_ARMED) {
        release_turn_locked(false);
    }
    s_physical_replaced_automatic = false;
    if (settle_automatic) {
        settle_local_voice_locked(false, MOSAICO_RT_VOICE_READY, NULL);
    }

    if (!ready) {
        ESP_LOGW(TAG, "PTT refused: XiaoZhi audio session is not ready");
        board_post_voice(MOSAICO_RT_VOICE_CONNECTING, "AI 小智连接中，请稍后重试");
        turn_lock_give();
        return false;
    }
    if (!capture_available || start_failed) {
        ESP_LOGW(TAG, "PTT refused: microphone capture is unavailable");
        board_post_voice(MOSAICO_RT_VOICE_ERROR, "Microphone capture unavailable");
    }
    turn_lock_give();
    return false;
}

void board_voice_ptt_stop(void)
{
    if (!turn_lock_take()) {
        return;
    }
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }
    /* A physical stop is an explicit single-turn boundary. Automatic AFE
     * endpointing uses board_voice_wake_stop() and preserves its conversation. */
    release_turn_locked(true);
    cancel_conversation_locked();
    s_physical_replaced_automatic = false;
    update_wake_gate_locked(mosaico_voice_is_ready());
    turn_lock_give();
}

void board_voice_capture_lost(void)
{
    board_audio_barge_in();
    if (!turn_lock_take()) return;
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }

    /* Capture loss is not a user endpoint. Cancel before releasing the low
     * level latch so partial or empty audio is never submitted as a question. */
    ESP_LOGI(TAG, "voice turn cancelled: capture lost");
    mosaico_voice_cancel_turn();
    release_turn_locked(true);
    cancel_conversation_locked();
    s_physical_replaced_automatic = false;
    settle_local_voice_locked(false, MOSAICO_RT_VOICE_ERROR, NULL);
    turn_lock_give();
}

void board_voice_cancel_turn(void)
{
    /* Mute at the atomic playback boundary before waiting for the turn lock.
     * Codec I2C remains owned by the audio task, so this is safe on the UI task. */
    board_audio_barge_in();
    if (!turn_lock_take()) {
        return;
    }
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }
    const board_voice_turn_owner_t owner = atomic_load_explicit(
            &s_turn_owner, memory_order_acquire);
    const bool ended_automatic =
            owner == BOARD_VOICE_TURN_WAKE_ACTIVE ||
            owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE ||
            owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING ||
            owner == BOARD_VOICE_TURN_PROMPT_ACTIVE ||
            s_realtime_followup_token != 0;

    /* Publish cancellation before the normal capture STOP boundary. If the
     * owner wakes between these calls, it clears the turn queue; the later
     * STOP is then intentionally unmatched instead of becoming PROCESSING. */
    mosaico_voice_cancel_turn();
    release_turn_locked(true);
    cancel_conversation_locked();
    s_physical_replaced_automatic = false;
    mosaico_wake_set_voice_ready(false);
    mosaico_wake_set_manual_turn_ready(false);
    /* A passive follow-up has no cloud transition to close it, and an
     * automatic capture can still be queued behind this cancellation. */
    settle_local_voice_locked(ended_automatic, MOSAICO_RT_VOICE_READY, NULL);
    turn_lock_give();
}


esp_err_t mosaico_board_voice_prompt(const char *utf8_text)
{
    if (utf8_text == NULL || utf8_text[0] == '\0' ||
            strnlen(utf8_text, MOSAICO_VOICE_TEXT_PROMPT_MAX_BYTES + 1u) >
                    MOSAICO_VOICE_TEXT_PROMPT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!turn_lock_take()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!voice_service_ready_locked() || !board_network_is_online() ||
            !mosaico_voice_is_ready() ||
            !atomic_load_explicit(&s_product_wake_allowed,
                                  memory_order_acquire)) {
        turn_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    if (s_voice_turn_busy) {
        if (s_conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP &&
                (s_turn_owner == BOARD_VOICE_TURN_NONE ||
                 s_turn_owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING) &&
                !atomic_load_explicit(&s_voice_response_active, memory_order_acquire)) {
            /* The fetch owner decides after a fresh frame. Its normal timeout
             * callback retires the exact core token before a later retry. */
            (void)mosaico_wake_followup_finish_idle(s_conversation.generation);
        }
        turn_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    if (turn_owner_is_product_audio(s_turn_owner)) {
        release_turn_locked(false);
    }
    if (s_turn_owner != BOARD_VOICE_TURN_NONE) {
        turn_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    s_handsfree_origin = BOARD_VOICE_WAKE_ORIGIN_KEYWORD;
    s_turn_owner = BOARD_VOICE_TURN_PROMPT_ACTIVE;
    s_voice_turn_busy = true;
    s_wake_barge_allowed = false;
    atomic_store_explicit(&s_voice_response_active, false,
                          memory_order_release);
    update_product_audio_focus_locked();
    update_wake_gate_locked(false);
    board_network_set_realtime(true);

    if (!mosaico_voice_prompt(utf8_text)) {
        release_turn_locked(false);
        settle_local_voice_locked(false, MOSAICO_RT_VOICE_READY, NULL);
        turn_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    board_post_voice(MOSAICO_RT_VOICE_PROMPT, NULL);
    ESP_LOGI(TAG, "product text prompt queued bytes=%u",
             (unsigned)strlen(utf8_text));
    turn_lock_give();
    return ESP_OK;
}

bool board_voice_wake_start(board_voice_wake_origin_t origin)
{
    const bool speech_barge = origin == BOARD_VOICE_WAKE_ORIGIN_SPEECH_BARGE;
    if (!turn_lock_take()) {
        return false;
    }
    /* Each origin needs its own product permission: a product that denies
     * the wake word can still serve the lock-key hold. */
    if (!voice_service_ready_locked() ||
            !wake_origin_allowed(origin) ||
            !board_network_is_online() || !mosaico_voice_is_ready() ||
            !board_audio_capture_available()) {
        turn_lock_give();
        return false;
    }
    /* Close the detection-vs-status race defensively. WakeNet is disabled
     * during capture and PROCESSING, but a detection callback already queued
     * on the AFE task can reach this mutex after the phase has changed. */
    const bool phase_allows_wake = board_voice_wake_phase_allows(
            speech_barge, s_voice_turn_busy, s_wake_barge_allowed);
    if ((s_voice_turn_busy && !s_wake_barge_allowed) ||
            !phase_allows_wake) {
        ESP_LOGI(TAG, "%s ignored while current voice phase is not replaceable",
                 wake_origin_name(origin));
        turn_lock_give();
        return false;
    }
    if (speech_barge && CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE &&
            s_turn_owner == BOARD_VOICE_TURN_NONE &&
            board_voice_conversation_active(&s_conversation) &&
            atomic_load_explicit(&s_voice_response_active,
                                 memory_order_acquire)) {
        const uint32_t request_id =
                mosaico_voice_realtime_barge_begin();
        if (request_id == 0) {
            ESP_LOGI(TAG,
                     "speech barge ignored after realtime generation changed");
            turn_lock_give();
            return false;
        }
        /* Keep the conversation deadline, server audio session, codec and UDP
         * cadence intact. Only this local detector token owns the utterance
         * endpoint; the voice owner performs the generation-fenced abort. */
        s_realtime_barge_request_id = request_id;
        s_wake_barge_allowed = false;
        s_turn_owner = BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE;
        update_product_audio_focus_locked();
        update_wake_gate_locked(false);
        board_network_set_realtime(true);
        ESP_LOGI(TAG, "same-lease realtime speech barge request=%u",
                 (unsigned)request_id);
        turn_lock_give();
        return true;
    }
    if (turn_owner_is_product_audio(s_turn_owner)) {
        if (s_turn_owner == BOARD_VOICE_TURN_PRODUCT_EFFECT) {
            schedule_product_effect_reference_tail_locked();
        }
        board_voice_playback_claim_invalidate(&s_playback_claim);
        board_audio_barge_in();
        s_turn_owner = BOARD_VOICE_TURN_NONE;
    }
    if (s_turn_owner != BOARD_VOICE_TURN_NONE) {
        turn_lock_give();
        return false;
    }

    /* A wake word heard during an older reply starts a fresh hands-free
     * session and resets its hard cap. It never inherits a pending detector
     * token from the conversation it interrupted. */
    s_wake_barge_allowed = false;
    cancel_conversation_locked();
    s_turn_owner = BOARD_VOICE_TURN_WAKE_ACTIVE;
    update_product_audio_focus_locked();
    update_wake_gate_locked(false);
    board_audio_barge_in();
    if (speech_barge) {
        mosaico_voice_barge_arm();
    } else {
        mosaico_voice_wake_arm();
    }
    s_realtime_followup_expiry_pending = false;
    if (!board_audio_ptt_start()) {
        mosaico_voice_ptt_disarm();
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        update_product_audio_focus_locked();
        update_wake_gate_locked(mosaico_voice_is_ready());
        board_network_set_realtime(false);
        turn_lock_give();
        return false;
    }
    /* The accepted wake now owns a fresh capture turn. Clear the superseded
     * response before publishing WAKE so its asynchronous cue can share the
     * new turn. board_audio_barge_in() already invalidated old playback. */
    atomic_store_explicit(&s_voice_response_active, false,
                          memory_order_release);
    s_voice_turn_busy = true;
    s_handsfree_origin = origin;
#if CONFIG_MOSAICO_VOICE_NOTIFY
    board_voice_media_cancel();
#endif
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
    atomic_store(&s_wake_started_ms, (uint32_t)(esp_timer_get_time() / 1000) | 1u);
#endif
    (void)board_voice_conversation_begin(
            &s_conversation, esp_timer_get_time(),
            CONFIG_MOSAICO_WAKE_CONTINUOUS_SESSION_MAX_SECONDS);
    /* Baseline the end-of-session counter at conversation start so a goodbye
     * consumed by an earlier, unrelated turn cannot end this conversation. */
    s_seen_session_end_seq = mosaico_voice_session_end_seq();
    board_network_set_realtime(true);
    board_post_voice(MOSAICO_RT_VOICE_WAKE, mosaico_wake_phrase());
    turn_lock_give();
    return true;
}

void board_voice_wake_stop(void)
{
    if (!turn_lock_take()) {
        return;
    }
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }
    if (s_turn_owner == BOARD_VOICE_TURN_WAKE_ACTIVE) {
        /* The AFE has already accounted this endpoint as completed, so do not
         * turn it into a cancellation while releasing the audio slot. */
        (void)board_voice_conversation_capture_finished(&s_conversation);
        release_turn_locked(false);
        update_wake_gate_locked(mosaico_voice_is_ready());
    } else if (s_turn_owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE) {
        const uint32_t request_id = s_realtime_barge_request_id;
        const bool ended = mosaico_voice_realtime_barge_end(request_id);
        s_realtime_barge_request_id = 0;
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        update_product_audio_focus_locked();
        update_wake_gate_locked(false);
        ESP_LOGI(TAG, "same-lease realtime speech barge %s request=%u",
                 ended ? "ended" : "superseded",
                 (unsigned)request_id);
    }
    turn_lock_give();
}

void board_voice_followup_speech(uint32_t generation)
{
    if (!turn_lock_take()) {
        mosaico_wake_cancel_turn();
        return;
    }
    const uint32_t realtime_followup_token = s_realtime_followup_token;
    const bool realtime_pending =
            CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE &&
            realtime_followup_token != 0 &&
            s_turn_owner == BOARD_VOICE_TURN_NONE;
    const bool manual_pending = realtime_followup_token == 0 &&
            s_turn_owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING;
    const bool current = voice_service_ready_locked() &&
            (realtime_pending || manual_pending) &&
            s_conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP &&
            s_conversation.generation == generation;
    if (!current) {
        turn_lock_give();
        mosaico_wake_cancel_turn();
        return;
    }
    const bool online = board_network_is_online();
    if (!handsfree_allowed_locked() ||
            !online || !mosaico_voice_is_ready() ||
            !board_audio_capture_available()) {
        mosaico_wake_cancel_turn();
        release_turn_locked(true);
        cancel_conversation_locked();
        settle_local_voice_locked(
                true,
                online ? MOSAICO_RT_VOICE_ERROR : MOSAICO_RT_VOICE_OFFLINE,
                online ? "Microphone capture unavailable" : NULL);
        turn_lock_give();
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    if (now_us >= s_conversation.hard_deadline_us) {
        mosaico_wake_cancel_turn();
        if (realtime_pending) {
            expire_realtime_followup_locked(realtime_followup_token);
        }
        (void)board_voice_conversation_followup_timeout(
                &s_conversation, generation);
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        settle_local_voice_locked(false, MOSAICO_RT_VOICE_READY, NULL);
        ESP_LOGI(TAG, "hands-free session reached hard deadline");
        board_post_voice(MOSAICO_RT_VOICE_READY, NULL);
        turn_lock_give();
        return;
    }

    if (realtime_pending) {
        const uint32_t request_id =
                mosaico_voice_realtime_followup_begin(
                        realtime_followup_token);
        if (request_id == 0) {
            /* A replacement START may have invalidated the core token before
             * its PROCESSING/SPEAKING callback can acquire this mutex. Stop
             * only the already-qualified local detector: preserving the board
             * token and conversation lets that status retire the exact wake
             * generation and re-arm follow-up after the replacement drains.
             * A terminal status owns the same cleanup if the lease closed. */
            mosaico_wake_cancel_turn();
            ESP_LOGI(TAG,
                     "same-lease follow-up speech superseded generation=%u token=%u",
                     (unsigned)generation,
                     (unsigned)realtime_followup_token);
            turn_lock_give();
            return;
        }

        /* begin() consumes the opaque token. From this point the returned
         * admission ID owns only this utterance's endpoint/cancel mailbox. */
        s_realtime_followup_token = 0;
        if (!board_voice_conversation_followup_speech(
                    &s_conversation, generation, now_us)) {
            mosaico_voice_realtime_barge_cancel(request_id);
            mosaico_wake_cancel_turn();
            cancel_conversation_locked();
            settle_local_voice_locked(false, MOSAICO_RT_VOICE_READY, NULL);
            board_post_voice(MOSAICO_RT_VOICE_READY, NULL);
            turn_lock_give();
            return;
        }

        s_realtime_barge_request_id = request_id;
        s_wake_barge_allowed = false;
        s_turn_owner = BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE;
        update_product_audio_focus_locked();
        update_wake_gate_locked(false);
        board_network_set_realtime(true);
        ESP_LOGI(TAG,
                 "same-lease follow-up speech generation=%u request=%u",
                 (unsigned)generation, (unsigned)request_id);
        turn_lock_give();
        return;
    }

    if (!board_voice_conversation_followup_speech(
                &s_conversation, generation, now_us)) {
        turn_lock_give();
        mosaico_wake_cancel_turn();
        return;
    }

    s_turn_owner = BOARD_VOICE_TURN_WAKE_ACTIVE;
    update_product_audio_focus_locked();
    update_wake_gate_locked(false);
    board_audio_barge_in();
    /* VAD confirmation happens after speech onset. Preserve the PCM already
     * accumulated in mosaico_voice's ring so the first word is not clipped. */
    mosaico_voice_followup_arm();
    if (!board_audio_ptt_start()) {
        mosaico_voice_ptt_disarm();
        mosaico_wake_cancel_turn();
        s_turn_owner = BOARD_VOICE_TURN_NONE;
        cancel_conversation_locked();
        settle_local_voice_locked(true, MOSAICO_RT_VOICE_ERROR,
                                  "Microphone capture unavailable");
        turn_lock_give();
        return;
    }

    board_network_set_realtime(true);
    ESP_LOGI(TAG, "hands-free follow-up speech generation=%u",
             (unsigned)generation);
    turn_lock_give();
}

void board_voice_followup_timeout(uint32_t generation)
{
    if (!turn_lock_take()) return;
    const uint32_t realtime_followup_token = s_realtime_followup_token;
    const bool realtime_pending =
            CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE &&
            realtime_followup_token != 0 &&
            s_turn_owner == BOARD_VOICE_TURN_NONE;
    const bool manual_pending = realtime_followup_token == 0 &&
            s_turn_owner == BOARD_VOICE_TURN_FOLLOWUP_PENDING;
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }

    if (realtime_pending) {
        const bool current =
                s_conversation.state == BOARD_VOICE_CONVERSATION_FOLLOWUP &&
                s_conversation.generation == generation;
        if (!current || !try_expire_realtime_followup_locked(
                                  realtime_followup_token)) {
            /* START or lease close won the core boundary. Preserve the board
             * token/conversation so the corresponding replacement or terminal
             * status can consume the exact state instead of losing playback. */
            ESP_LOGI(TAG,
                     "realtime follow-up timeout superseded generation=%u token=%u",
                     (unsigned)generation,
                     (unsigned)realtime_followup_token);
            turn_lock_give();
            return;
        }
        s_realtime_followup_expiry_pending = true;
        if (!board_voice_conversation_followup_timeout(
                    &s_conversation, generation)) {
            /* Serialized validation above makes this unreachable, but keep the
             * accepted core expiry fail-closed if the conversation helper ever
             * gains another transition. */
            cancel_conversation_locked();
        }
    } else if (!manual_pending ||
            !board_voice_conversation_followup_timeout(
                    &s_conversation, generation)) {
        turn_lock_give();
        return;
    }
    s_turn_owner = BOARD_VOICE_TURN_NONE;
    settle_local_voice_locked(false, MOSAICO_RT_VOICE_READY, NULL);
    ESP_LOGI(TAG, "hands-free follow-up timed out generation=%u",
             (unsigned)generation);
    board_post_voice(MOSAICO_RT_VOICE_READY, NULL);
    turn_lock_give();
}
