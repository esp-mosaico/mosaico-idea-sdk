/* Owns: the voice owner's status on its way to the runtime.
 * Tested by: board_voice_manual_turn (compiles it), board_source_contracts,
 * voice_source_contracts, voice_realtime_followup_state; hardware. */
/**
 * mosaico_voice status -> runtime status bridge.
 *
 * status_changed() runs on the voice owner task for every status the
 * owner publishes. Under the turn mutex it mirrors the phase into the turn
 * arbiter (the busy flag, realtime Wi-Fi, the reply's playback epoch, the
 * AEC reference, follow-up arming and session ends) and then posts the
 * mapped status to the runtime. It also escalates a XiaoZhi transport that
 * cannot reconnect to a Wi-Fi re-association.
 */
#include "board_voice_internal.h"

#include <stdatomic.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "mosaico_voice.h"
#include "mosaico_wake.h"

static const char *TAG = "board_voice";

/* Consecutive transport reconnect attempts with no READY in between. The
 * XiaoZhi transport owns its own retry cadence, but it retries the same
 * broken path forever: in the field it burned minutes at ~26 s per attempt,
 * every one a TLS connect timeout, while the same host answered a laptop on
 * the same AP in 170 ms. Only a reboot cleared it — i.e. the wedged state
 * was below the transport, in the netif. After this many failures the board
 * re-associates Wi-Fi, which is the part the reboot was really doing. */
#define VOICE_RECONNECT_ESCALATE_ATTEMPTS 4
#define VOICE_REASSOCIATE_COOLDOWN_US (60LL * 1000 * 1000)
static uint8_t s_reconnect_attempts;
static int64_t s_last_reassociate_us;
uint32_t s_seen_session_end_seq;
bool s_realtime_barge_playback_cancelled;

static bool status_needs_realtime_wifi(mosaico_voice_status_t status)
{
    switch (status) {
    case MOSAICO_VOICE_STATUS_CONNECTING:
    case MOSAICO_VOICE_STATUS_ACTIVATION:
    case MOSAICO_VOICE_STATUS_LISTENING:
    case MOSAICO_VOICE_STATUS_PROCESSING:
    case MOSAICO_VOICE_STATUS_SPEAKING:
    case MOSAICO_VOICE_STATUS_USER_TEXT:
    case MOSAICO_VOICE_STATUS_ASSISTANT_TEXT:
        return true;
    default:
        return false;
    }
}

static void update_voice_turn_busy_locked(mosaico_voice_status_t status)
{
    switch (status) {
    case MOSAICO_VOICE_STATUS_LISTENING:
    case MOSAICO_VOICE_STATUS_PROCESSING:
    case MOSAICO_VOICE_STATUS_SPEAKING:
        s_voice_turn_busy = true;
        break;
    case MOSAICO_VOICE_STATUS_OFFLINE:
    case MOSAICO_VOICE_STATUS_CONNECTING:
    case MOSAICO_VOICE_STATUS_ACTIVATION:
    case MOSAICO_VOICE_STATUS_READY:
    case MOSAICO_VOICE_STATUS_ERROR:
#if CONFIG_MOSAICO_BOARD_PERF_TELEMETRY
        atomic_store(&s_wake_started_ms, 0);
#endif
        s_voice_turn_busy = false;
        break;
    case MOSAICO_VOICE_STATUS_USER_TEXT:
    case MOSAICO_VOICE_STATUS_ASSISTANT_TEXT:
    default:
        break;
    }
}

static mosaico_rt_voice_status_t map_status(mosaico_voice_status_t status)
{
    switch (status) {
    case MOSAICO_VOICE_STATUS_OFFLINE: return MOSAICO_RT_VOICE_OFFLINE;
    case MOSAICO_VOICE_STATUS_CONNECTING: return MOSAICO_RT_VOICE_CONNECTING;
    case MOSAICO_VOICE_STATUS_ACTIVATION: return MOSAICO_RT_VOICE_ACTIVATION;
    case MOSAICO_VOICE_STATUS_READY: return MOSAICO_RT_VOICE_READY;
    case MOSAICO_VOICE_STATUS_LISTENING: return MOSAICO_RT_VOICE_LISTENING;
    case MOSAICO_VOICE_STATUS_PROCESSING: return MOSAICO_RT_VOICE_PROCESSING;
    case MOSAICO_VOICE_STATUS_SPEAKING: return MOSAICO_RT_VOICE_SPEAKING;
    case MOSAICO_VOICE_STATUS_USER_TEXT: return MOSAICO_RT_VOICE_USER_TEXT;
    case MOSAICO_VOICE_STATUS_ASSISTANT_TEXT: return MOSAICO_RT_VOICE_ASSISTANT_TEXT;
    case MOSAICO_VOICE_STATUS_ERROR:
    default:
        return MOSAICO_RT_VOICE_ERROR;
    }
}

void status_changed(mosaico_voice_status_t status, const char *detail, void *ctx)
{
    (void)ctx;
    if (!turn_lock_take()) return;
    if (!voice_service_ready_locked()) {
        turn_lock_give();
        return;
    }

    if (status == MOSAICO_VOICE_STATUS_ERROR) {
        /* ERROR is diagnostic, not an audio-generation boundary. It can be a
         * transient CHAT_ERROR/PTT-busy report, or it can arrive after the
         * voice owner closed an old generation while a physical replacement
         * was already admitted. Do not release the untagged board owner or
         * disturb realtime Wi-Fi/AEC/focus here. READY+session_end_seq and
         * CONNECTING/OFFLINE are the authoritative terminal transitions. */
        board_post_voice(MOSAICO_RT_VOICE_ERROR, detail);
        turn_lock_give();
        return;
    }

    if (status == MOSAICO_VOICE_STATUS_READY ||
            status == MOSAICO_VOICE_STATUS_OFFLINE ||
            status == MOSAICO_VOICE_STATUS_CONNECTING ||
            status == MOSAICO_VOICE_STATUS_ACTIVATION) {
        s_realtime_followup_expiry_pending = false;
    }

    /* Keep every callback side effect inside the lifecycle lock. Shutdown
     * either follows and overrides these publications, or wins first and makes
     * the callback a no-op. No late status can reopen audio, WakeNet or Wi-Fi. */
    board_network_set_realtime(status_needs_realtime_wifi(status));
    update_voice_turn_busy_locked(status);
    if ((status == MOSAICO_VOICE_STATUS_PROCESSING ||
            status == MOSAICO_VOICE_STATUS_SPEAKING) &&
            s_realtime_followup_expiry_pending) {
        /* The board timeout published its exact core expiry before this
         * response arrived, but the core owner may not have reconciled that
         * mailbox yet. Publish cancellation synchronously from the callback:
         * voice_accept_tts_start() rechecks it before playback-ready commit. */
        s_realtime_followup_expiry_pending = false;
        mosaico_voice_cancel_turn();
        atomic_store_explicit(&s_voice_playback_tts_generation, 0,
                              memory_order_release);
        atomic_store_explicit(&s_voice_playback_epoch,
                              BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                              memory_order_release);
        s_wake_barge_allowed = false;
        atomic_store_explicit(&s_voice_response_active, false,
                              memory_order_release);
        set_playback_reference(BOARD_PLAYBACK_REFERENCE_VOICE, false);
        update_product_audio_focus_locked();
        update_wake_gate_locked(false);
        ESP_LOGI(TAG, "rejected response after realtime follow-up expiry");
        turn_lock_give();
        return;
    }
    if ((status == MOSAICO_VOICE_STATUS_PROCESSING ||
            status == MOSAICO_VOICE_STATUS_SPEAKING) &&
            s_realtime_followup_token != 0) {
        /* A locally admitted same-lease turn consumes its token before the
         * owner can publish either phase. A non-consumed token therefore
         * belongs to a replacement response. Restore RESPONSE before the
         * phase switch so a direct SPEAKING callback can mark it as spoken. */
        (void)replace_armed_realtime_followup_locked();
    }
    switch (status) {
    case MOSAICO_VOICE_STATUS_PROCESSING:
        atomic_store_explicit(&s_voice_playback_tts_generation, 0,
                              memory_order_release);
        (void)board_voice_conversation_capture_finished(&s_conversation);
        s_wake_barge_allowed = false;
        atomic_store_explicit(&s_voice_response_active, true,
                              memory_order_release);
        break;
    case MOSAICO_VOICE_STATUS_SPEAKING: {
        (void)board_voice_conversation_capture_finished(&s_conversation);
        (void)board_voice_conversation_mark_spoken(&s_conversation);
        /* Realtime playback keeps its UDP lease but locally qualifies
         * near-end speech before opening actual PCM. This prevents residual
         * echo from becoming a cloud turn while preserving speech barge-in. */
        s_wake_barge_allowed = true;
        atomic_store_explicit(&s_voice_response_active, true,
                              memory_order_release);
        const board_audio_playback_epoch_t previous_epoch =
                atomic_load_explicit(&s_voice_playback_epoch,
                                     memory_order_acquire);
        const uint32_t previous_generation = atomic_exchange_explicit(
                &s_voice_playback_tts_generation, 0,
                memory_order_acq_rel);
        if (previous_generation != 0) {
            /* A direct START->START replacement has no PROCESSING edge. Stop
             * the exact old low-level writer before preparing a new epoch.
             * Its sticky mute request also drains the already queued tail. */
            (void)board_audio_cancel_playback_epoch(previous_epoch);
        }
        if (previous_generation != 0 ||
                s_realtime_barge_playback_cancelled) {
            atomic_store_explicit(&s_voice_playback_epoch,
                                  BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                                  memory_order_release);
        }
        const uint32_t tts_generation =
                mosaico_voice_active_tts_generation();
        if (tts_generation == 0) {
            /* A physical/core boundary may win while this callback waits for
             * the board lock. The preceding exact epoch is already retired;
             * leave the public board token closed and do not arm a new writer. */
            ESP_LOGE(TAG, "SPEAKING published without a TTS generation");
            atomic_store_explicit(&s_voice_playback_epoch,
                                  BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                                  memory_order_release);
            break;
        }
        const board_audio_playback_epoch_t epoch =
                board_audio_prepare_response();
        atomic_store_explicit(&s_voice_playback_epoch, epoch,
                              memory_order_release);
        s_realtime_barge_playback_cancelled = false;
        atomic_store_explicit(&s_voice_playback_tts_generation,
                              tts_generation, memory_order_release);
        /* Playback has begun, so replacement can no longer erase a request
         * that is still waiting for its first server response. */
        mosaico_wake_allow_rearm();
        break;
    }
    case MOSAICO_VOICE_STATUS_USER_TEXT:
    case MOSAICO_VOICE_STATUS_ASSISTANT_TEXT:
        /* Transcript decorations arrive mid-response; keep the state. */
        break;
    default:
        atomic_store_explicit(&s_voice_playback_tts_generation, 0,
                              memory_order_release);
        s_wake_barge_allowed = false;
        atomic_store_explicit(&s_voice_response_active, false,
                              memory_order_release);
        break;
    }
    if (status != MOSAICO_VOICE_STATUS_USER_TEXT &&
            status != MOSAICO_VOICE_STATUS_ASSISTANT_TEXT) {
        /* The response playback feeds the codec loopback; publishing it as
         * the AEC reference lets WakeNet listen through the speaker output
         * (the fetch loop re-applies AEC from this flag every cycle). */
        set_playback_reference(BOARD_PLAYBACK_REFERENCE_VOICE,
                               status == MOSAICO_VOICE_STATUS_SPEAKING);
    }
    if ((status == MOSAICO_VOICE_STATUS_PROCESSING ||
            status == MOSAICO_VOICE_STATUS_SPEAKING) &&
            s_turn_owner == BOARD_VOICE_TURN_WAKE_ACTIVE) {
        /* A server-side phase change can beat local endpointing. Release
         * the automatic audio slot as part of the same owner transition. */
        release_turn_locked(true);
    } else if (status == MOSAICO_VOICE_STATUS_SPEAKING &&
               s_turn_owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE) {
        /* The replacement START is a stronger boundary than a late local END.
         * Its media guard is already active, so retire only the detector token. */
        release_turn_locked(true);
    } else if ((status == MOSAICO_VOICE_STATUS_PROCESSING ||
                status == MOSAICO_VOICE_STATUS_SPEAKING ||
                status == MOSAICO_VOICE_STATUS_READY) &&
               s_turn_owner == BOARD_VOICE_TURN_PROMPT_ACTIVE) {
        /* Once submitted, the ordinary response lifecycle owns the audio
         * session. READY also settles an open/send failure before a response
         * phase was published. */
        release_turn_locked(false);
    } else if ((status == MOSAICO_VOICE_STATUS_LISTENING ||
                status == MOSAICO_VOICE_STATUS_PROCESSING ||
                status == MOSAICO_VOICE_STATUS_SPEAKING) &&
               turn_owner_is_product_audio(s_turn_owner)) {
        /* A newly accepted voice phase always has audio focus. */
        release_turn_locked(false);
    } else if (status == MOSAICO_VOICE_STATUS_OFFLINE ||
               status == MOSAICO_VOICE_STATUS_CONNECTING ||
               status == MOSAICO_VOICE_STATUS_ACTIVATION) {
        /* mosaico_voice clears its own turn queue on these terminal states;
         * mirror that transition in board_audio so its active latch cannot
         * poison the next press. */
        release_turn_locked(true);
        cancel_conversation_locked();
    }
    if (status == MOSAICO_VOICE_STATUS_READY) {
        s_reconnect_attempts = 0;
    } else if (status == MOSAICO_VOICE_STATUS_CONNECTING) {
        if (s_reconnect_attempts < UINT8_MAX) s_reconnect_attempts++;
        if (s_reconnect_attempts >= VOICE_RECONNECT_ESCALATE_ATTEMPTS) {
            const int64_t now_us = esp_timer_get_time();
            if (s_last_reassociate_us == 0 ||
                now_us - s_last_reassociate_us >= VOICE_REASSOCIATE_COOLDOWN_US) {
                s_last_reassociate_us = now_us;
                s_reconnect_attempts = 0;
                board_network_reassociate("XiaoZhi transport cannot reconnect");
            }
        }
    }

    uint32_t end_seq = s_seen_session_end_seq;
    bool session_ended = false;
    if (status == MOSAICO_VOICE_STATUS_READY) {
        end_seq = mosaico_voice_session_end_seq();
        session_ended = end_seq != s_seen_session_end_seq;
        s_seen_session_end_seq = end_seq;
        if (session_ended &&
                board_voice_conversation_active(&s_conversation)) {
            /* Unlike a stale READY emitted by a blocking open, an advanced
             * session-end sequence is an authoritative terminal boundary.
             * Release an initial capture that the voice hard limit retired so
             * its delayed STOP fence cannot leave board/audio ownership busy.
             * A physical replacement cancels the conversation first, keeping
             * a delayed READY from releasing that newer producer. */
            release_turn_locked(true);
            cancel_conversation_locked();
        }
    }
    if (status == MOSAICO_VOICE_STATUS_READY &&
            s_realtime_followup_token != 0) {
        /* A same-lease wait never performs a blocking reopen, so READY cannot
         * be the manual path's stale-open callback. It is a terminal lease
         * boundary and must retire both exact local/core qualifications. */
        cancel_conversation_locked();
    }
    if (status == MOSAICO_VOICE_STATUS_LISTENING &&
            CONFIG_MOSAICO_VOICE_SERVER_REALTIME_ENABLE &&
            s_turn_owner == BOARD_VOICE_TURN_NONE &&
            s_conversation.state == BOARD_VOICE_CONVERSATION_RESPONSE &&
            s_conversation.spoken_response) {
        /* The realtime owner has drained spoken TTS at a generation-fenced
         * media boundary. Keep its transport/audio lease, but immediately use
         * the same local quiet-then-speech gate as manual follow-up. No board
         * capture owner exists until that gate fires. */
        const board_voice_realtime_followup_arm_result_t arm_result =
                arm_realtime_followup_locked();
        if (arm_result == BOARD_VOICE_REALTIME_FOLLOWUP_ARM_SUPERSEDED) {
            ESP_LOGI(TAG,
                     "same-lease follow-up arm superseded by voice generation");
        } else if (arm_result != BOARD_VOICE_REALTIME_FOLLOWUP_ARMED) {
            ESP_LOGW(TAG,
                     "same-lease follow-up arm rejected; closing conversation");
            mosaico_voice_cancel_turn();
            cancel_conversation_locked();
        }
    }
    update_product_audio_focus_locked();
    const bool conversation_active =
            board_voice_conversation_active(&s_conversation);
    update_wake_gate_locked(status == MOSAICO_VOICE_STATUS_READY &&
                            !conversation_active);
    if (status == MOSAICO_VOICE_STATUS_PROCESSING) {
        /* This callback runs on the voice owner after STOP_LISTENING. Any
         * playback that was in flight at physical barge-in has completed, so
         * the next accepted response may safely unmute the codec. */
        if (s_turn_owner == BOARD_VOICE_TURN_REALTIME_BARGE_ACTIVE) {
            /* Stop the old generation now, but do not admit a replacement
             * playback epoch until its exact SPEAKING callback. Otherwise an
             * already-decoded old packet could borrow the new global epoch. */
            board_audio_barge_in();
            atomic_store_explicit(&s_voice_playback_epoch,
                                  BOARD_AUDIO_PLAYBACK_EPOCH_INVALID,
                                  memory_order_release);
            s_realtime_barge_playback_cancelled = true;
        } else {
            board_audio_playback_epoch_t epoch =
                    board_audio_prepare_response();
            atomic_store_explicit(&s_voice_playback_epoch, epoch,
                                  memory_order_release);
            s_realtime_barge_playback_cancelled = false;
        }
    }

    if (status == MOSAICO_VOICE_STATUS_READY && conversation_active) {
        if (s_conversation.state != BOARD_VOICE_CONVERSATION_RESPONSE) {
            /* A blocking audio-channel open can finish after ARM/START arrived
             * and emit a stale READY. The cloud owner suppresses that
             * transition, but retain this defensive gate for transports with
             * the same blocking-open behavior. */
            s_voice_turn_busy = true;
            board_network_set_realtime(true);
            update_product_audio_focus_locked();
            update_wake_gate_locked(false);
            ESP_LOGD(TAG, "ignored transient READY during conversation state=%u",
                     (unsigned)s_conversation.state);
            turn_lock_give();
            return;
        }
        if (!session_ended &&
                CONFIG_MOSAICO_WAKE_PASSIVE_FOLLOWUP_ENABLE &&
                arm_followup_locked()) {
            /* READY means decoded TTS and its DMA guard have drained. Keep the
             * conversation card open, but do not open a cloud audio channel
             * until local VAD confirms that the user actually speaks. */
            board_post_voice(MOSAICO_RT_VOICE_LISTENING, NULL);
            turn_lock_give();
            return;
        }
        /* A server goodbye or a product "退下" request ended the session:
         * close the conversation instead of re-arming follow-up listening.
         * Before this gate the goodbye READY was indistinguishable from an
         * ordinary end of turn and the device kept listening. */
        cancel_conversation_locked();
        update_product_audio_focus_locked();
        update_wake_gate_locked(mosaico_voice_is_ready());
    }
    board_post_voice(map_status(status), detail);
    turn_lock_give();
}
