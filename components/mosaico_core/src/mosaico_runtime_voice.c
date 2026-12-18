/* Owns: microphone consent and capture, the voice status and transcript, the
 * activation state, and what the voice card and the activation page show;
 * they draw behind the UI seam and report here through runtime_ui_event().
 * Tested by: board_source_contracts, ui_seam_boundary; the parity lock and
 * tools/gsp_runtime_run.py run it. */
#include "mosaico_runtime_internal.h"

static struct {
  /* The card and the activation page are built. */
  bool built;
  bool voice_focused, controls_pointer;
  bool voice_manually_collapsed, navigation_preview, turn_dismissed;
  /* Whether the card and the activation page show: state that routing and
   * ownership decide on. Their drawing follows it. */
  bool card_visible, activation_visible;
  /* The transcript changed since a label last drew it. */
  bool voice_detail_dirty;
  bool voice_activation_deferred;
  bool voice_binding_pending;
  bool voice_activation_pointer_active;
  bool voice_activation_later_pressed;
  /* Persists the wake-word origin across capture, processing and playback.
   * voice_auto only describes the currently open automatic capture window. */
  bool voice_handsfree;
  bool voice_auto;
  bool voice_touch;
  bool voice_touch_hold;
  mosaico_rt_voice_status_t voice_status;
  const char *emotion;
  bool notifying, camera_waiting;
  char media_detail[MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY];
  char activation_code[7];
  bool activation_code_dirty;
  bool activation_requested;
  uint32_t activation_deadline, activation_check_ms;
  char voice_detail[MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY];
  char product_answer[MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY];
  bool product_answer_pending;
  bool voice_detail_assistant;
  bool voice_detail_transcript;
  uint32_t voice_reveal_ms;
  uint32_t voice_ready_dismiss_ms;
  bool mic_armed, key_voice_active;
} s_voice;

/* Brief reading window after a turn settles back to READY in collapsed capsule
 * mode; paused while expanded so long-reply reading never auto-closes. */
#define VOICE_READY_AUTO_DISMISS_MS 2500u

/* Transcripts use the conversation font once the card exists. */
static mosaico_ui_font_t voice_text_font(void) {
  return s_voice.built ? MOSAICO_UI_FONT_CONVERSATION : MOSAICO_UI_FONT_BODY_24;
}

static bool voice_reply_needs_expansion(void) {
  if (!s_voice.voice_detail_assistant || !s_voice.voice_detail[0]) return false;
  return mosaico_ui_voice_detail_overflows(s_voice.voice_detail);
}

static void voice_card_show(bool show) {
  if (!s_voice.built) return;
  s_voice.card_visible = show;
  mosaico_ui_voice_card_show(show);
}

static void voice_activation_page_show(bool show) {
  if (!s_voice.built) return;
  s_voice.activation_visible = show;
  mosaico_ui_activation_page_show(show);
}

static bool ch_voice_modal_visible(void) {
  return R.boot_covering || chrome_guide_visible();
}

/* The card hides (its bars still, its transcript hidden), and so does the
 * activation page. */
static void ch_voice_hide(void) {
  if (s_voice.built) s_voice.card_visible = false;
  mosaico_ui_voice_hide();
  voice_activation_page_show(false);
}

static bool ch_voice_activation_has_code(void) {
  return s_voice.activation_code[0] != '\0';
}

static void ch_voice_activation_show(void) {
  if (!s_voice.built) return;
  chrome_toast_dismiss();
  s_voice.card_visible = false;
  s_voice.activation_visible = true;
  /* Transport diagnostics must not overwrite the in-progress binding code. */
  if (mosaico_ui_activation_show(
          ch_voice_activation_has_code() ? s_voice.activation_code : NULL,
          s_voice.activation_code_dirty, R.lang_en))
    s_voice.activation_code_dirty = false;
}

void ch_voice_activation_defer_action(void) {
  const bool was_deferred = s_voice.voice_activation_deferred;
  mosaico_rt_voice_activation_defer();
  if (!was_deferred && s_voice.voice_activation_deferred) {
    chrome_cue(MOSAICO_UI_CUE_TAP);
    chrome_toast_show(R.lang_en ? "Continue later in Connection"
                                : "稍后可从「连接」继续",
                      runtime_now());
  }
}

static void ch_voice_activation_later_pressed(void) {
  const bool was_deferred = s_voice.voice_activation_deferred;
  ch_voice_activation_defer_action();
  if (!was_deferred && s_voice.voice_activation_deferred)
    chrome_haptic(MOSAICO_HAPTIC_TICK);
}

static void ch_voice_present(mosaico_rt_voice_status_t status) {
  if (!s_voice.built) return;
  if (s_voice.navigation_preview) return;
  const bool setup = status == MOSAICO_RT_VOICE_ACTIVATION ||
                     status == MOSAICO_RT_VOICE_CONNECTING;
  if (runtime_pairing_visible() || R.st.boot_stage || chrome_guide_visible() ||
      (setup && (!s_voice.activation_requested || s_voice.voice_activation_deferred))) {
    ch_voice_hide();
    return;
  }
  if (status == MOSAICO_RT_VOICE_ACTIVATION && !s_voice.activation_code[0]) {
    ch_voice_hide();
    return;
  }
  if (s_voice.activation_requested && s_voice.activation_code[0] && setup)
    status = MOSAICO_RT_VOICE_ACTIVATION;
  /* A product that owns the voice dialog renders the conversation surface
   * itself (it still receives all statuses/transcripts through on_voice);
   * the runtime card would double up on top of it. Activation pairing codes
   * and connecting progress are transport/setup surfaces outside the
   * conversation dialog, so they stay runtime-owned, as does every state
   * while no product is started (boot, product stop). */
  if (runtime_product_owns_voice_ui() &&
      status != MOSAICO_RT_VOICE_ACTIVATION &&
      status != MOSAICO_RT_VOICE_CONNECTING) {
    ch_voice_hide();
    return;
  }
  if (ch_voice_modal_visible() && status != MOSAICO_RT_VOICE_ACTIVATION) {
    ch_voice_hide();
    return;
  }
  if (status == MOSAICO_RT_VOICE_ACTIVATION) {
    ch_voice_activation_show();
    return;
  }
  voice_activation_page_show(false);

  bool show = true;
  bool bars = true;
  bool animate = false;
  bool show_detail = s_voice.voice_detail[0] != '\0';
  mosaico_ui_voice_label_t label = MOSAICO_UI_VOICE_CONNECTING;
  const bool tap_to_finish = s_voice.voice_touch && !s_voice.voice_touch_hold;

  /* Status chrome keeps the product font while the transcript label uses the
   * separately mapped common CJK font. */
  switch (status) {
    case MOSAICO_RT_VOICE_CONNECTING:
      label = MOSAICO_UI_VOICE_CONNECTING;
      /* Idle reconnect is a background transport detail, not a modal state.
       * Showing the 164 px animated sheet on every server idle timeout looked
       * like a reboot and created a measured 129 ms render spike. */
      show = R.st.ptt || (show_detail && s_voice.voice_detail_assistant);
      bars = false;
      break;
    case MOSAICO_RT_VOICE_LISTENING:
      label = s_voice.voice_handsfree ? MOSAICO_UI_VOICE_LISTENING_SPEAK :
              tap_to_finish ? MOSAICO_UI_VOICE_LISTENING_TAP
                            : MOSAICO_UI_VOICE_LISTENING_RELEASE;
      animate = true;
      break;
    case MOSAICO_RT_VOICE_PROCESSING:
      label = MOSAICO_UI_VOICE_THINKING;
      bars = true;
      animate = true;
      break;
    case MOSAICO_RT_VOICE_SPEAKING:
      label = MOSAICO_UI_VOICE_REPLYING;
      animate = true;
      break;
    case MOSAICO_RT_VOICE_READY:
      if (R.st.ptt) {
        label = tap_to_finish ? MOSAICO_UI_VOICE_LISTENING_TAP
                              : MOSAICO_UI_VOICE_LISTENING_RELEASE;
        animate = true;
      } else {
        show = show_detail;
        label = s_voice.voice_detail_assistant ? MOSAICO_UI_VOICE_REPLY
                                               : MOSAICO_UI_VOICE_TRANSCRIBED;
        bars = false;
      }
      break;
    case MOSAICO_RT_VOICE_OFFLINE:
      label = MOSAICO_UI_VOICE_OFFLINE;
      show = show_detail && s_voice.voice_detail_assistant;
      bars = false;
      break;
    case MOSAICO_RT_VOICE_ERROR:
      label = MOSAICO_UI_VOICE_ERROR;
      show = show_detail && s_voice.voice_detail_assistant;
      bars = false;
      break;
    case MOSAICO_RT_VOICE_USER_TEXT:
    case MOSAICO_RT_VOICE_ASSISTANT_TEXT:
    case MOSAICO_RT_VOICE_WAKE:
    default:
      show = false;
      break;
  }

  if (!show) {
    ch_voice_hide();
    return;
  }

  /* ACTIVATION returned above (it uses the full-screen binding page), so the
   * detail is always conversation text. */
  const mosaico_mode_t *mode = &R.ad->modes[R.st.mode];
  const char *display = show_detail ? s_voice.voice_detail : NULL;
  if (s_voice.camera_waiting) {
    display = R.lang_en ? "Press Action within 5s to take a photo"
                        : "请在 5 秒内按动作键确认拍照";
    label = MOSAICO_UI_VOICE_THINKING;
    bars = false;
    animate = false;
  } else if (display && s_voice.emotion && s_voice.voice_detail_assistant && s_voice.voice_detail_transcript) {
    size_t used = 0;
    s_voice.media_detail[0] = 0;
    mosaico_text_append(s_voice.media_detail, sizeof s_voice.media_detail, &used,
                        "%s %s", s_voice.emotion, display);
    display = s_voice.media_detail;
  }
  const mosaico_ui_voice_t view = {
    .status = (uint8_t)status,
    .label = (uint8_t)label,
    .lang_en = R.lang_en,
    .bars = bars,
    .animate = animate,
    .processing = status == MOSAICO_RT_VOICE_PROCESSING,
    .focused = s_voice.voice_focused,
    .context = R.lang_en ? mode->en : mode->zh,
    .detail = display,
    .detail_dirty = s_voice.voice_detail_dirty,
    .assistant = s_voice.camera_waiting || s_voice.voice_detail_assistant,
  };
  if (mosaico_ui_voice_present(&view)) s_voice.voice_detail_dirty = false;
  if (!s_voice.voice_focused && !s_voice.voice_manually_collapsed &&
      voice_reply_needs_expansion()) {
    s_voice.voice_focused = true;
    mosaico_ui_voice_layout(true);
  }
  if (!s_voice.card_visible) {
    chrome_toast_dismiss();
    mosaico_ui_voice_layout(s_voice.voice_focused);
  }
  voice_card_show(true);
}

bool mosaico_rt_voice_camera_wait(bool waiting) {
  if (waiting && (!s_voice.built || !s_voice.card_visible || s_voice.turn_dismissed ||
                  runtime_product_owns_voice_ui())) return false;
  if (s_voice.camera_waiting != waiting) {
    s_voice.camera_waiting = waiting;
    s_voice.voice_detail_dirty = true;
    if (s_voice.built && s_voice.card_visible && !s_voice.turn_dismissed) {
      chrome_voice_refresh();
    }
  }
  return true;
}

void mosaico_rt_voice_media(bool notification, const char *text) {
  if (!s_voice.built || !text) return;
  if (!notification) {
    static const struct { const char *name, *face; } emotions[] = {
      {"happy", "(^_^)"}, {"laughing", "(^o^)"}, {"funny", "(^o^)"},
      {"sad", "(T_T)"}, {"crying", "(T_T)"}, {"angry", "(>_<)"},
      {"surprised", "(O_O)"}, {"shocked", "(O_O)"}, {"confused", "(?_?)"},
      {"thinking", "(-_-)"}, {"sleepy", "(-.-) zZ"}, {"relaxed", "(^.^)"},
      {"loving", "<3"}, {"embarrassed", "(^_^;)"}, {"cool", "B-)"},
    };
    s_voice.emotion = NULL;
    s_voice.voice_detail_dirty = true;
    for (size_t i = 0; i < sizeof emotions / sizeof *emotions; ++i)
      if (!strcmp(emotions[i].name, text)) s_voice.emotion = emotions[i].face;
    if (s_voice.card_visible && !s_voice.notifying) ch_voice_present(s_voice.voice_status);
    return;
  }
  if (!*text) {
    if (s_voice.notifying) {
      s_voice.notifying = false;
      s_voice.voice_detail_dirty = true;
      ch_voice_present(s_voice.voice_status);
    }
    return;
  }
  if (s_voice.voice_status != MOSAICO_RT_VOICE_READY || R.st.ptt || s_voice.activation_visible ||
      runtime_product_owns_voice_ui() || ch_voice_modal_visible()) return;
  s_voice.notifying = true;
  mosaico_ui_text_filter(voice_text_font(), s_voice.media_detail, sizeof s_voice.media_detail, text);
  const mosaico_ui_voice_t view = {
    .status = MOSAICO_RT_VOICE_SPEAKING, .label = MOSAICO_UI_VOICE_REPLY,
    .lang_en = R.lang_en, .assistant = true, .detail_dirty = true,
    .context = R.lang_en ? "Notification" : "语音通知", .detail = s_voice.media_detail,
  };
  mosaico_ui_voice_layout(false);
  mosaico_ui_voice_present(&view);
  voice_card_show(true);
}

void chrome_voice_refresh(void) {
  ch_voice_present(s_voice.voice_status);
}

/* A microphone turn that cannot start: the card falls back, an error cue
 * plays and a toast gives the reason. The lock-key hold, the press-to-talk
 * press and a product tap share it. allowed=false means the product policy
 * denies voice right now; anything else asks the user to retry while the AI
 * connects. */
static void voice_start_failed(bool allowed, uint32_t now) {
  mosaico_chrome_status_t status = {.battery_percent = -1, .hour = -1, .minute = -1};
  mosaico_hw_chrome_status(&status);
  if (status.ai_claw) {
    /* Not a failure to retry: ESP-Claw owns the AI entry point. */
    chrome_cue(MOSAICO_UI_CUE_ERROR);
    chrome_haptic(MOSAICO_HAPTIC_DOUBLE);
    chrome_toast_show(R.lang_en ? "Voice is off in Claw mode" : "Claw 模式下语音不可用", now);
    return;
  }
  ch_voice_present(s_voice.voice_status == MOSAICO_RT_VOICE_READY
                     ? MOSAICO_RT_VOICE_CONNECTING : s_voice.voice_status);
  chrome_cue(MOSAICO_UI_CUE_ERROR);
  chrome_haptic(MOSAICO_HAPTIC_DOUBLE);
  chrome_toast_show(
      allowed ? (R.lang_en ? "AI is connecting · try again shortly"
                           : "AI 正在连接 · 请稍后重试")
              : (R.lang_en ? "Voice is unavailable in this mode"
                           : "当前模式不可使用语音"),
      now);
}

void mosaico_rt_voice_activation_defer(void) {
  /* A late status cannot revive an operation the user left. */
  s_voice.voice_activation_deferred = true;
  s_voice.activation_requested = false;
  if (s_voice.activation_visible || s_voice.voice_status == MOSAICO_RT_VOICE_ACTIVATION ||
      s_voice.voice_status == MOSAICO_RT_VOICE_CONNECTING) {
    ch_voice_hide();
  }
}

static void product_voice_settle_for_interaction(void) {
  const mosaico_product_voice_event_t voice = {
    .status = MOSAICO_PRODUCT_VOICE_READY,
  };
  runtime_product_voice(&voice);
}

/* A conversation is in flight — which is NOT the same as the capture window.
 * R.st.ptt covers only the microphone: it clears the moment the server moves
 * to PROCESSING, while the assistant is still about to speak for another ten
 * seconds. Anything that must not interrupt a conversation has to ask this,
 * not st.ptt. */
bool voice_turn_in_flight(void) {
  switch (s_voice.voice_status) {
    case MOSAICO_RT_VOICE_LISTENING:
    case MOSAICO_RT_VOICE_PROCESSING:
    case MOSAICO_RT_VOICE_SPEAKING:
    case MOSAICO_RT_VOICE_WAKE:
      return true;
    default:
      break;
  }
  return s_voice.key_voice_active || s_voice.voice_touch || s_voice.voice_auto ||
         s_voice.voice_handsfree || R.st.ptt;
}

static bool voice_cancel_turn(bool touch_guard) {
  if (runtime_product_owns_voice_ui()) {
    /* The product renders and controls the voice dialog; its own on_tap
     * decides what a tap means (end / next question / ignore). Do not
     * blanket-cancel the turn out from under it. */
    return false;
  }
  const bool active = voice_turn_in_flight();
  if (!active && !s_voice.voice_detail_transcript && !s_voice.product_answer_pending) return false;
  s_voice.product_answer_pending = false;

  /* A committed navigation or explicit End dismisses the complete turn.
   * Clear runtime ownership
   * immediately so a stale lock-key UP or product microphone release cannot
   * reopen/settle the cancelled turn while the voice owner closes its audio
   * channel asynchronously. */
  if (active) {
    mosaico_hw_voice_cancel();
    if (touch_guard) runtime_keys_cancel_for_touch(runtime_clock_now());
  }
  s_voice.key_voice_active = false;
  s_voice.mic_armed = false;
  s_voice.voice_handsfree = false;
  s_voice.voice_auto = false;
  s_voice.voice_touch_hold = false;
  s_voice.voice_touch = false;
  R.st.ptt = false;
  s_voice.voice_status = MOSAICO_RT_VOICE_READY;
  runtime_voice_clear_detail();
  s_voice.turn_dismissed = true;
  s_voice.voice_reveal_ms = 0;
  ch_voice_hide();
  /* The board closes the transport turn asynchronously. Settle the product's
   * own conversation surface on this same input frame so a canvas-rendered
   * listening/processing state cannot remain visible until READY comes back
   * through the voice queue. The later transport READY is idempotent. */
  product_voice_settle_for_interaction();
  return true;
}

bool mosaico_rt_voice_cancel_for_interaction(void) {
  /* The key guard protects a physical-key cycle from a screen interaction
   * that ended its turn: a key held now, or an edge still queued behind the
   * touch that caused this cancel. A product navigating on its own (an MCP
   * command, a data event) has neither, and arming the guard then would only
   * swallow the user's next deliberate lock-key press. */
  return voice_cancel_turn(runtime_keys_down() || runtime_gesture_pointer_cycle());
}

static bool product_voice_touch_stop(uint32_t now, bool released) {
  if (!s_voice.voice_touch || !R.st.ptt) return false;
  const bool was_hold = s_voice.voice_touch_hold;
  s_voice.voice_touch_hold = false;
  s_voice.voice_touch = false;
  R.st.ptt = false;
  mosaico_hw_mic_stop();
  ch_voice_hide();
  chrome_cue(MOSAICO_UI_CUE_VOICE_END);
  if (released || was_hold) {
    chrome_toast_show(R.lang_en ? "Released · transcribing…"
                                : "松开 · 结束聆听，转录中…", now);
  } else {
    chrome_toast_show(R.lang_en ? "Tap ended · transcribing…"
                                : "点按结束 · 转录中…", now);
  }
  return true;
}

static bool product_voice_touch_start(uint32_t now, bool hold) {
  if (s_voice.voice_touch && R.st.ptt) {
    return hold && s_voice.voice_touch_hold;
  }

  if (!runtime_product_supports_voice() ||
      !product_content_visible() || R.st.ptt || s_voice.voice_auto ||
      runtime_keys_down() || s_voice.mic_armed) {
    return false;
  }

  const bool allowed = product_voice_allowed(
      MOSAICO_PRODUCT_VOICE_SOURCE_MANUAL_PTT);
  if (!allowed) {
    chrome_cue(MOSAICO_UI_CUE_ERROR);
    chrome_haptic(MOSAICO_HAPTIC_DOUBLE);
    chrome_toast_show(R.lang_en ? "Voice is unavailable in this mode"
                                : "当前模式不可使用语音", now);
    return false;
  }

  runtime_voice_clear_detail();
  s_voice.mic_armed = true;
  mosaico_hw_mic_arm();
  const bool started = mosaico_hw_mic_start();
  mosaico_hw_mic_disarm();
  s_voice.mic_armed = false;
  if (!started) {
    s_voice.voice_touch_hold = false;
    s_voice.voice_touch = false;
    R.st.ptt = false;
    voice_start_failed(true, now);
    return false;
  }

  s_voice.voice_auto = false;
  s_voice.voice_handsfree = false;
  s_voice.turn_dismissed = false;
  s_voice.voice_touch = true;
  s_voice.voice_touch_hold = hold;
  R.st.ptt = true;
  R.last_activity_ms = now;
  ch_voice_present(MOSAICO_RT_VOICE_LISTENING);
  chrome_cue(MOSAICO_UI_CUE_VOICE_BEGIN);
  return true;
}

bool mosaico_rt_product_voice_toggle(void) {
  const uint32_t now = runtime_now();
  if (s_voice.voice_touch && R.st.ptt) {
    return product_voice_touch_stop(now, false);
  }
  return product_voice_touch_start(now, false);
}

bool mosaico_rt_product_voice_press(void) {
  return product_voice_touch_start(runtime_now(), true);
}

bool mosaico_rt_product_voice_release(void) {
  return product_voice_touch_stop(runtime_now(), true);
}

bool mosaico_rt_product_voice_interrupt(void) {
  const uint32_t now = runtime_now();
  if (runtime_keys_down()) return false;   /* A physical key owns the turn. */
  if (runtime_product_supports_voice() && !runtime_product_owns_voice_ui()) {
    /* A recognized transcript may remain after the service is READY. End
     * that presentation too before a product raises its confirmation. */
    return voice_cancel_turn(false);
  }
  if (s_voice.voice_touch && R.st.ptt) {
    /* An open product tap-to-talk capture ends through its normal stop path
     * so the board sees the usual DISARM/STOP boundary. */
    return product_voice_touch_stop(now, false);
  }
  if (!runtime_product_supports_voice()) {
    return false;
  }
  if (s_voice.voice_status != MOSAICO_RT_VOICE_LISTENING &&
      s_voice.voice_status != MOSAICO_RT_VOICE_PROCESSING &&
      s_voice.voice_status != MOSAICO_RT_VOICE_SPEAKING) {
    return false;
  }
  if (s_voice.voice_auto || s_voice.voice_handsfree) {
    /* Release the complete wake-word conversation exactly like physical
     * input, even while it is processing or playing a reply. */
    s_voice.voice_handsfree = false;
    s_voice.voice_auto = false;
    R.st.ptt = false;
  }
  /* Product navigation dismisses the whole automatic conversation. A direct
   * cancel also settles a passive local follow-up, where the cloud owner is
   * already READY and therefore has no later status transition to emit. */
  mosaico_hw_voice_cancel();
  R.last_activity_ms = now;
  ch_voice_hide();
  return true;
}

/* Keep callback-scoped protocol strings out of runtime state. Besides
 * bounding memory, this avoids splitting a multi-byte UTF-8 code point and
 * flattens transcripts to the runtime's single-line voice chrome. */
static void voice_copy_line(char *dst, size_t cap, const char *src) {
  (void)mosaico_text_copy_line_ellipsis(dst, cap, src);
}

static void product_voice_notify(mosaico_rt_voice_status_t status,
                                 const char *detail, uint32_t now) {
  mosaico_product_voice_event_t voice = {
    .status = (uint8_t)status,
  };
  voice_copy_line(voice.text, sizeof(voice.text), detail);
  runtime_product_voice(&voice);
  product_emit(MOSAICO_PRODUCT_EVENT_VOICE, &voice, sizeof(voice), now);
}

void mosaico_rt_product_voice_answer(const char *utf8_text) {
  if (utf8_text && utf8_text[0]) {
    /* on_voice runs inside the incoming event. Present on the next tick so
     * the enclosing USER_TEXT cannot overwrite the product's answer. */
    voice_copy_line(s_voice.product_answer, sizeof s_voice.product_answer, utf8_text);
    s_voice.product_answer_pending = true;
  }
}

void mosaico_rt_voice_event(mosaico_rt_voice_status_t status, const char *detail) {
  if (status == MOSAICO_RT_VOICE_PROMPT) {
    /* A new product notification can follow End without a physical wake.
     * Retain dismissal fences for old events until this explicit boundary. */
    s_voice.turn_dismissed = false;
    s_voice.voice_handsfree = false;
    s_voice.voice_auto = false;
    R.st.ptt = false;
    runtime_voice_clear_detail();
    status = MOSAICO_RT_VOICE_PROCESSING;
  }
  if ((unsigned)status > (unsigned)MOSAICO_RT_VOICE_WAKE) {
    status = MOSAICO_RT_VOICE_ERROR;
    detail = R.lang_en ? "Invalid voice status" : "语音状态失败";
  }

  char line[sizeof s_voice.voice_detail];
  char toast[sizeof s_voice.voice_detail + 40];
  voice_copy_line(line, sizeof line, detail);
  uint32_t now = runtime_now();
  const bool binding_completed = status == MOSAICO_RT_VOICE_READY &&
      s_voice.voice_binding_pending && s_voice.activation_requested;
  if (status == MOSAICO_RT_VOICE_ACTIVATION) {
    s_voice.voice_binding_pending = true;
    char code[7] = {0};
    if (!mosaico_hw_binding_code(code) && strlen(line) == 6 &&
        strspn(line, "0123456789") == 6) memcpy(code, line, 7);
    if (strcmp(s_voice.activation_code, code)) {
      memcpy(s_voice.activation_code, code, 7);
      s_voice.activation_code_dirty = true;
    }
  }
  if (status == MOSAICO_RT_VOICE_READY || status == MOSAICO_RT_VOICE_ERROR ||
      status == MOSAICO_RT_VOICE_OFFLINE) {
    s_voice.voice_binding_pending = false;
    s_voice.activation_requested = false;
    s_voice.activation_code[0] = 0;
    s_voice.activation_code_dirty = true;
    s_voice.voice_activation_deferred = true;
  }
  /* Transport cancellation is asynchronous. Already queued text and playback
   * statuses cannot reopen a turn after End/navigation; a new wake or explicit
   * microphone start opens presentation again. Setup/status events still pass. */
  const bool turn_event = status == MOSAICO_RT_VOICE_USER_TEXT ||
       status == MOSAICO_RT_VOICE_ASSISTANT_TEXT ||
       status == MOSAICO_RT_VOICE_LISTENING ||
       status == MOSAICO_RT_VOICE_PROCESSING ||
       status == MOSAICO_RT_VOICE_SPEAKING;
  if (s_voice.turn_dismissed && turn_event) return;
  mosaico_private_scheduler_voice(status);
  product_voice_notify(status, line, now);
  /* A serialized product callback may itself dismiss this turn. */
  if (s_voice.turn_dismissed && turn_event) return;

  if (status == MOSAICO_RT_VOICE_WAKE || status == MOSAICO_RT_VOICE_LISTENING ||
      status == MOSAICO_RT_VOICE_READY) s_voice.emotion = NULL;
  if (status != MOSAICO_RT_VOICE_READY) s_voice.notifying = false;
  if (status == MOSAICO_RT_VOICE_WAKE) {
    s_voice.turn_dismissed = false;
    /* WAKE is also emitted as part of some manual server turns. Preserve an
     * existing key/touch owner instead of reclassifying it as automatic. */
    s_voice.voice_handsfree = !s_voice.key_voice_active && !s_voice.voice_touch;
    s_voice.voice_auto = s_voice.voice_handsfree;
    R.st.ptt = true;
    s_voice.voice_status = MOSAICO_RT_VOICE_LISTENING;
    runtime_voice_clear_detail();
    R.last_activity_ms = now;
    if (R.st.off) mosaico_rt_set_off(false);
    ch_voice_present(MOSAICO_RT_VOICE_LISTENING);
    chrome_cue(MOSAICO_UI_CUE_WAKE);
    chrome_haptic(MOSAICO_HAPTIC_CLICK);
    return;
  }

  /* Transcript events decorate the current listening/processing/speaking
   * state; they are messages, not state transitions. Keep the latest line in
   * the existing bounded buffer so the UI remains useful without allocating
   * a second transcript history in scarce internal SRAM. */
  if (status == MOSAICO_RT_VOICE_USER_TEXT ||
      status == MOSAICO_RT_VOICE_ASSISTANT_TEXT) {
    const bool assistant = status == MOSAICO_RT_VOICE_ASSISTANT_TEXT;
    const char *prefix = status == MOSAICO_RT_VOICE_USER_TEXT
                           ? (R.lang_en ? "You · " : "说话 · ")
                           : (R.lang_en ? "XiaoZhi · " : "助手 · ");
    /* Preserve the provider payload for product callbacks, but normalize the
     * system display copy one code point at a time. A rare missing character
     * becomes a middle dot instead of a font's square placeholder. */
    char visible[sizeof line];
    const char *message = line;
    if (assistant && (!strncmp(line, "% self.", 7) || !strncmp(line, "%self.", 6)))
      message = R.lang_en ? "Working…" : "正在处理…";
    mosaico_ui_text_filter(voice_text_font(), visible, sizeof visible, message);
    size_t detail_used = 0;
    s_voice.voice_detail[0] = '\0';
    mosaico_text_append(s_voice.voice_detail, sizeof s_voice.voice_detail, &detail_used,
                      "%s", prefix);
    mosaico_text_append(s_voice.voice_detail, sizeof s_voice.voice_detail, &detail_used,
                      "%s", visible[0] ? visible : "text unavailable");
    s_voice.voice_detail_dirty = true;
    s_voice.voice_detail_assistant = status == MOSAICO_RT_VOICE_ASSISTANT_TEXT;
    s_voice.voice_detail_transcript = true;
    R.last_activity_ms = now;
    chrome_voice_refresh();
    return;
  }

  /* Whether this status ends or updates a turn the user is taking part in.
   * The transport also reports CONNECTING and ERROR on its own while it
   * retries in the background (up to every 30 s when the server is down). */
  const bool user_turn = voice_turn_in_flight();
  s_voice.voice_status = status;
  if (s_voice.voice_touch && status != MOSAICO_RT_VOICE_LISTENING &&
      status != MOSAICO_RT_VOICE_READY) {
    /* A server endpoint can move to PROCESSING before the second tap. Release
     * the physical capture owner here as well so a touch turn can never leave
     * the microphone locked for the next wake-word or lock-key turn. */
    mosaico_hw_mic_stop();
    s_voice.voice_touch_hold = false;
    s_voice.voice_touch = false;
    R.st.ptt = false;
  }
  if (status == MOSAICO_RT_VOICE_LISTENING && s_voice.voice_handsfree &&
      !s_voice.key_voice_active && !s_voice.voice_touch) {
    /* The board opens a new local follow-up window after each reply. Restore
     * the automatic-capture presentation without losing the session origin. */
    s_voice.voice_auto = true;
    R.st.ptt = true;
  } else if (s_voice.voice_auto) {
    /* Processing and playback close only this capture window. The separate
     * hands-free flag keeps the wake-word conversation alive for follow-up. */
    s_voice.voice_auto = false;
    R.st.ptt = false;
  }
  switch (status) {
    case MOSAICO_RT_VOICE_READY:
    case MOSAICO_RT_VOICE_OFFLINE:
    case MOSAICO_RT_VOICE_ERROR:
    case MOSAICO_RT_VOICE_CONNECTING:
    case MOSAICO_RT_VOICE_ACTIVATION:
      s_voice.voice_handsfree = false;
      s_voice.voice_auto = false;
      break;
    default:
      break;
  }
  if (status == MOSAICO_RT_VOICE_ACTIVATION) {
    runtime_voice_clear_detail();
    mosaico_ui_text_filter(voice_text_font(), s_voice.voice_detail,
                           sizeof s_voice.voice_detail, line);
    s_voice.voice_detail_dirty = true;
    s_voice.voice_detail_assistant = false;
  } else if (status == MOSAICO_RT_VOICE_LISTENING) {
    runtime_voice_clear_detail();
  } else if (status == MOSAICO_RT_VOICE_READY && !s_voice.voice_detail_transcript) {
    /* Activation details are session setup data, not conversation history. */
    s_voice.voice_detail[0] = '\0';
  }

  /* A conversation keeps the screen awake; background reconnects do not,
   * or an unreachable server would keep the screen on all night. */
  if (status == MOSAICO_RT_VOICE_LISTENING || status == MOSAICO_RT_VOICE_PROCESSING ||
      status == MOSAICO_RT_VOICE_SPEAKING ||
      (status == MOSAICO_RT_VOICE_ERROR && user_turn))
    R.last_activity_ms = now;

  if (status == MOSAICO_RT_VOICE_ERROR && user_turn) {
    /* Only a turn the user started fails audibly. A background retry that
     * fails has nobody waiting for it; the status bar shows the state. */
    snprintf(toast, sizeof toast, "%s%s",
             R.lang_en ? "Voice error · " : "语音失败 · ",
             line[0] ? line : (R.lang_en ? "Please retry" : "请重试"));
    chrome_cue(MOSAICO_UI_CUE_ERROR);
    chrome_haptic(MOSAICO_HAPTIC_DOUBLE);
    /* product_voice_notify() runs synchronously before this branch. A product
     * that owns the voice UI can therefore claim its modal error surface in
     * on_voice(); keep the runtime toast only as the fallback when it did not.
     * The cue and haptic remain runtime-owned in both cases. */
    const bool product_voice_error_presented =
        runtime_product_owns_voice_ui() && runtime_product_modal();
    if (!product_voice_error_presented) chrome_toast_show(toast, now);
  } else if (status == MOSAICO_RT_VOICE_OFFLINE && line[0] && user_turn) {
    snprintf(toast, sizeof toast, "%s%s",
             R.lang_en ? "Voice offline · " : "语音已离线 · ", line);
    chrome_toast_show(toast, now);
  }

  if (status == MOSAICO_RT_VOICE_READY && !R.st.ptt && s_voice.voice_detail_transcript &&
      !s_voice.voice_focused && !runtime_product_owns_voice_ui()) {
    s_voice.voice_ready_dismiss_ms = mosaico_deadline_after(now, VOICE_READY_AUTO_DISMISS_MS);
  } else {
    s_voice.voice_ready_dismiss_ms = 0;
  }
  chrome_voice_refresh();
  if (binding_completed) {
    if (R.st.off) mosaico_rt_set_off(false);
    chrome_cue(MOSAICO_UI_CUE_CONFIRM);
    chrome_toast_show(R.lang_en
                        ? "XiaoZhi linked · ready to talk"
                        : "小智绑定成功 · 可以开始对话了",
                      now);
    R.toast_hide_ms = mosaico_deadline_after(now, 3000);
    if (R.st.sounds) {
      mosaico_hw_spoken_prompt(MOSAICO_SPOKEN_PROMPT_XIAOZHI_BOUND, R.lang_en);
    }
  }
  if (ch_voice_modal_visible()) s_voice.voice_reveal_ms = mosaico_deadline_after(now, 250);
}

/* What the voice card and the activation page report. */
void runtime_voice_event(mosaico_ui_event_t event) {
  switch (event) {
    case MOSAICO_UI_EV_VOICE_END:
      (void)mosaico_rt_voice_cancel_for_interaction();
      ch_voice_hide();
      s_voice.voice_focused = false;
      chrome_tap_feedback();
      break;
    case MOSAICO_UI_EV_VOICE_EXPAND_TOGGLE:
      s_voice.voice_focused = !s_voice.voice_focused;
      s_voice.voice_manually_collapsed = !s_voice.voice_focused;
      if (s_voice.voice_focused) {
        s_voice.voice_ready_dismiss_ms = 0;
      } else if (s_voice.voice_status == MOSAICO_RT_VOICE_READY && !R.st.ptt &&
                 s_voice.voice_detail_transcript) {
        s_voice.voice_ready_dismiss_ms = mosaico_deadline_after(runtime_now(), VOICE_READY_AUTO_DISMISS_MS);
      }
      mosaico_ui_voice_layout(s_voice.voice_focused);
      chrome_tap_feedback();
      break;
    case MOSAICO_UI_EV_ACTIVATION_LATER:
      ch_voice_activation_later_pressed();
      break;
    default:
      break;
  }
}

/* The card and the activation page are built (hidden) at start-up. */
void runtime_voice_init(void) {
  memset(&s_voice, 0, sizeof s_voice);
  s_voice.built = true;
  s_voice.voice_activation_deferred = true;
}

void runtime_voice_tick(uint32_t now) {
#if MOSAICO_WITH_XIAOZHI_SETUP_UI
  if (s_voice.activation_requested &&
      (!s_voice.activation_check_ms || mosaico_deadline_reached(now, s_voice.activation_check_ms))) {
    s_voice.activation_check_ms = mosaico_deadline_after(now, 500);
    char current[7] = {0};
    if (mosaico_hw_binding_code(current) && strcmp(current, s_voice.activation_code)) {
      memcpy(s_voice.activation_code, current, sizeof current);
      s_voice.activation_code_dirty = true;
      if (current[0]) ch_voice_activation_show();
      else {
        voice_activation_page_show(false);
        s_voice.activation_deadline = mosaico_deadline_after(now, 30000);
      }
    }
    if (!s_voice.activation_code[0] && mosaico_deadline_reached(now, s_voice.activation_deadline)) {
      mosaico_rt_voice_activation_defer();
      chrome_toast_show(R.lang_en ? "Retry in Connection" : "请从「连接」重试", now);
    }
  }
#endif
  if (s_voice.product_answer_pending) {
    char answer[sizeof s_voice.product_answer];
    memcpy(answer, s_voice.product_answer, sizeof answer);
    s_voice.product_answer_pending = false;
    if (!s_voice.turn_dismissed)
      mosaico_rt_voice_event(MOSAICO_RT_VOICE_ASSISTANT_TEXT, answer);
  }
  if (mosaico_deadline_reached(now, s_voice.voice_reveal_ms)) {
    s_voice.voice_reveal_ms = 0;
    chrome_voice_refresh();
  }
  if (s_voice.voice_ready_dismiss_ms && mosaico_deadline_reached(now, s_voice.voice_ready_dismiss_ms)) {
    s_voice.voice_ready_dismiss_ms = 0;
    if (s_voice.card_visible && !s_voice.voice_focused &&
        s_voice.voice_status == MOSAICO_RT_VOICE_READY && !R.st.ptt && !s_voice.notifying) {
      runtime_voice_clear_detail();
      ch_voice_hide();
    }
  }
}

bool runtime_voice_controls_touch(int16_t x, int16_t y, bool pressed) {
  const bool visible = s_voice.card_visible;
  if (pressed && !s_voice.controls_pointer && !runtime_gesture_active() && visible &&
      y >= MOSAICO_SPEC_STATUS_BAR_H && y < MOSAICO_SPEC_HOME_ORIGIN_Y &&
      x >= 12 && x < MOSAICO_SPEC_SCREEN_D - 12) {
    if (mosaico_ui_voice_card_contains(x, y)) s_voice.controls_pointer = true;
  }
  const bool owned = s_voice.controls_pointer;
  if (!pressed) s_voice.controls_pointer = false;
  return owned;
}

bool runtime_voice_overlay_visible(void) {
  return s_voice.built && (s_voice.navigation_preview || s_voice.card_visible);
}

void runtime_voice_navigation_preview(bool active) {
  if (s_voice.navigation_preview == active) return;
  s_voice.navigation_preview = active;
  if (active) {
    voice_card_show(false);
    mosaico_ui_voice_bars(false, false);
  } else {
    chrome_voice_refresh();
  }
}

bool runtime_voice_activation_touch(int16_t x, int16_t y, bool pressed) {
  const bool activation_visible = s_voice.activation_visible;
  if (activation_visible || s_voice.voice_activation_pointer_active) {
    /* The board's gesture pump and the drawing consume the same pointer
     * sample. Do a direct hit test as a hardware-safe fallback for the
     * explicit Later action, while retaining the button's own report for
     * accessibility/simulator input. The pointer owner also swallows a
     * release after the page hides. */
    const mosaico_ui_act_hit_t hit =
        activation_visible ? mosaico_ui_activation_hit(x, y) : MOSAICO_UI_ACT_NONE;
    const bool later_hit = hit == MOSAICO_UI_ACT_LATER;
    if (pressed) {
      if (!s_voice.voice_activation_pointer_active) {
        s_voice.voice_activation_pointer_active = true;
        s_voice.voice_activation_later_pressed = later_hit;
      } else if (!later_hit) {
        s_voice.voice_activation_later_pressed = false;
      }
    } else {
      const bool invoke_later = activation_visible && s_voice.voice_activation_later_pressed && later_hit;
      s_voice.voice_activation_pointer_active = false;
      s_voice.voice_activation_later_pressed = false;
      if (invoke_later) ch_voice_activation_later_pressed();
    }
    return true;
  }
  return false;
}

bool runtime_voice_activation_visible(void) {
  return s_voice.activation_visible || s_voice.activation_requested;
}

bool runtime_voice_activation_available(void) {
  return s_voice.voice_status == MOSAICO_RT_VOICE_ACTIVATION ||
         s_voice.voice_binding_pending || s_voice.activation_requested;
}

bool runtime_voice_activation_open(void) {
  mosaico_chrome_status_t status = {0};
  mosaico_hw_chrome_status(&status);
  if (!status.wifi_online || status.ai_disabled || status.ai_ready) return false;
  char code[7] = {0};
  if (mosaico_hw_binding_code(code)) {
    memcpy(s_voice.activation_code, code, 7);
    s_voice.activation_code_dirty = true;
    s_voice.voice_binding_pending = code[0] != 0;
  }
  s_voice.voice_activation_deferred = false;
  s_voice.activation_requested = true;
  s_voice.activation_deadline = mosaico_deadline_after(runtime_now(), 30000);
  s_voice.activation_check_ms = runtime_now();
  if (s_voice.activation_code[0]) ch_voice_activation_show();
  else {
    bool requested = mosaico_hw_binding_retry();
    chrome_toast_show(requested ? (R.lang_en ? "Checking XiaoZhi…" : "正在检查小智…")
                                : (R.lang_en ? "Voice unavailable" : "语音不可用"), runtime_now());
    if (!requested) mosaico_rt_voice_activation_defer();
    return requested;
  }
  return s_voice.activation_visible;
}

void runtime_voice_reveal_after(uint32_t now, uint32_t delay_ms) {
  s_voice.voice_reveal_ms = mosaico_deadline_after(now, delay_ms);
}

bool runtime_voice_touch_capturing(void) {
  return s_voice.voice_touch && s_voice.voice_touch_hold && R.st.ptt;
}

void runtime_voice_clear_detail(void) {
  s_voice.voice_detail[0] = '\0';
  s_voice.voice_detail_transcript = false;
  s_voice.voice_detail_assistant = false;
  s_voice.voice_detail_dirty = true;
  s_voice.voice_focused = false;
  s_voice.voice_manually_collapsed = false;
  if (s_voice.built) {
    mosaico_ui_voice_layout(s_voice.voice_focused);
  }
}

bool runtime_voice_interrupt_for_key(void) {
  if (!runtime_product_owns_voice_ui()) return voice_cancel_turn(false);
  bool interrupted = false;
  if (s_voice.voice_touch) {
    (void)mosaico_rt_product_voice_toggle();
    interrupted = true;
  }
  if (s_voice.voice_auto || s_voice.voice_handsfree || R.st.ptt) {
    s_voice.voice_handsfree = false;
    s_voice.voice_auto = false;
    R.st.ptt = false;
    mosaico_hw_voice_cancel();
    ch_voice_hide();
    interrupted = true;
  }
  return interrupted;
}

void runtime_voice_key_begin(uint32_t now) {
  runtime_voice_clear_detail();
  s_voice.mic_armed =
      product_voice_allowed(MOSAICO_PRODUCT_VOICE_SOURCE_MANUAL_PTT);
  if (s_voice.mic_armed) mosaico_hw_mic_arm();
  if (s_voice.mic_armed && mosaico_hw_mic_start()) {
    s_voice.turn_dismissed = false;
    s_voice.key_voice_active = true;
    R.st.ptt = true;
    ch_voice_present(MOSAICO_RT_VOICE_LISTENING);
    chrome_cue(MOSAICO_UI_CUE_VOICE_BEGIN);
  } else {
    s_voice.key_voice_active = false;
    R.st.ptt = false;
    voice_start_failed(s_voice.mic_armed, now);
  }
}

void runtime_voice_key_disarm(void) {
  if (!s_voice.mic_armed) return;
  mosaico_hw_mic_disarm();
  s_voice.mic_armed = false;
}

bool runtime_voice_key_release(uint32_t now) {
  if (!s_voice.key_voice_active) return false;
  s_voice.key_voice_active = false;
  R.st.ptt = false;
  mosaico_hw_mic_stop();
  ch_voice_hide();
  chrome_cue(MOSAICO_UI_CUE_VOICE_END);
  chrome_toast_show(R.lang_en ? "Released · transcribing…"
                              : "松开 · 结束聆听，转录中…", now);
  return true;
}

void runtime_voice_stop(void) {
  /* Revoke processing before product state can be freed by on_stop. */
  mosaico_hw_set_wake_allowed(false);
  mosaico_hw_set_manual_voice_allowed(false);
  mosaico_hw_set_voice_processing_allowed(false);
  runtime_voice_key_disarm();
  if (s_voice.key_voice_active || R.st.ptt) mosaico_hw_mic_stop();
  s_voice.key_voice_active = false;
  R.st.ptt = false;
  s_voice.voice_handsfree = false;
  s_voice.voice_auto = false;
  s_voice.voice_touch_hold = false;
  s_voice.voice_touch = false;
  runtime_voice_clear_detail();
  s_voice.turn_dismissed = true;
  s_voice.navigation_preview = false;
  ch_voice_hide();
}

void runtime_voice_handsfree_begin(uint32_t now) {
  runtime_voice_clear_detail();
  const bool allowed =
      product_voice_allowed(MOSAICO_PRODUCT_VOICE_SOURCE_MANUAL_PTT);
  if (allowed && runtime_voice_activation_available()) {
    /* Unbound: the turn needs XiaoZhi linked first, so show how. */
    chrome_cue(MOSAICO_UI_CUE_ERROR);
    (void)mosaico_rt_setup_open(MOSAICO_SETUP_XIAOZHI);
    return;
  }
  /* The board serves this turn through the wake pipeline's lock-key gate: it
   * queues the request at once but starts a turn only while XiaoZhi is ready
   * and the product allows manual turns (the wake word may be denied), and
   * otherwise lets the request expire without a word. Refuse up front when
   * XiaoZhi is not ready so the user gets the usual feedback. */
  mosaico_chrome_status_t status = {.battery_percent = -1, .hour = -1, .minute = -1};
  mosaico_hw_chrome_status(&status);
  /* WAKE from the board establishes automatic capture and its chrome. */
  if (allowed && status.ai_ready && mosaico_hw_voice_handsfree_start()) return;
  voice_start_failed(allowed, now);
}

bool mosaico_rt_voice_start_handsfree(void) {
  if (R.st.off || R.st.boot_stage || R.st.panel_open) return false;
  runtime_voice_handsfree_begin(runtime_now());
  return true;
}

bool mosaico_rt_voice_overlay_active(void) {
  return runtime_voice_overlay_visible() || runtime_voice_activation_visible();
}

bool mosaico_rt_voice_cancel(void) {
  const bool cancelled = mosaico_rt_product_voice_interrupt() || voice_cancel_turn(false);
  if (!cancelled) {
    /* Also clear any passive follow-up window sitting in board_voice_turn.c */
    mosaico_hw_voice_cancel();
  }
  s_voice.voice_ready_dismiss_ms = 0;
  return true;
}
