/**
 * System UI cue vocabulary and shared renderer.
 *
 * Reviewed interaction recordings and Mosaico semantic motifs are exposed
 * through one stateless, offset-addressable API. Firmware and the host
 * simulator therefore use identical audio, including when a cue is mixed into
 * fixed 20 ms product-stream periods.
 */
#ifndef MOSAICO_UI_CUE_H
#define MOSAICO_UI_CUE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Stable hook payload values; append only. */
typedef enum {
  MOSAICO_UI_CUE_TAP = 0,      /* Consumed content/system tap. */
  MOSAICO_UI_CUE_KEY,          /* Physical key press (lock key / action key). */
  MOSAICO_UI_CUE_MODE_NEXT,    /* Mode swipe commit toward the next mode. */
  MOSAICO_UI_CUE_MODE_PREV,    /* Mode swipe commit toward the previous mode. */
  MOSAICO_UI_CUE_STYLE,        /* Bottom-edge upward style swipe commit. */
  MOSAICO_UI_CUE_PANEL_OPEN,   /* Settings panel opened by gesture. */
  MOSAICO_UI_CUE_PANEL_CLOSE,  /* Settings panel closed by an explicit action. */
  MOSAICO_UI_CUE_VOL,          /* Volume gesture released; previews loudness. */
  MOSAICO_UI_CUE_CONFIRM,      /* Positive completion (provisioning, charger). */
  MOSAICO_UI_CUE_ERROR,        /* Refused action or reported failure. */
  MOSAICO_UI_CUE_VOICE_BEGIN,  /* Microphone turn opened; listening starts. */
  MOSAICO_UI_CUE_VOICE_END,    /* Listening finished; transcription follows. */
  MOSAICO_UI_CUE_WAKE,         /* Local wake word accepted. */
  MOSAICO_UI_CUE_BOOT,         /* Startup identity. */
  MOSAICO_UI_CUE_COUNT,
} mosaico_ui_cue_t;

/** Canonical playback rate; matches the shared voice/product audio path. */
#define MOSAICO_UI_CUE_SAMPLE_RATE_HZ 16000u

/** Total length of one cue in samples at the given rate (0 if unknown cue). */
size_t mosaico_ui_cue_total_samples(mosaico_ui_cue_t cue, uint32_t sample_rate_hz);

/** Short ASCII identifier for logs and simulator assertions. */
const char *mosaico_ui_cue_name(mosaico_ui_cue_t cue);

/**
 * Return a direct read-only view of a precompiled cue at the canonical rate.
 *
 * The view points to immutable flash data and remains valid for the process
 * lifetime. NULL means this cue uses the renderer instead. sample_count is
 * set to zero on failure when provided.
 */
const int16_t *mosaico_ui_cue_pcm(mosaico_ui_cue_t cue, size_t *sample_count);

/**
 * Render cue samples [sample_offset, sample_offset + capacity) into out.
 *
 * Returns the number of samples written, which is short only when the cue
 * ends inside the requested range; 0 means the offset is at or past the end.
 */
size_t mosaico_ui_cue_render(mosaico_ui_cue_t cue, uint32_t sample_rate_hz,
                           size_t sample_offset, int16_t *out,
                           size_t capacity);

/**
 * Saturating-add the same sample range onto an existing PCM buffer.
 *
 * Mix counterpart of mosaico_ui_cue_render() for product-stream periods.
 * Returns the number of samples that received cue energy.
 */
size_t mosaico_ui_cue_mix(mosaico_ui_cue_t cue, uint32_t sample_rate_hz,
                        size_t sample_offset, int16_t *inout,
                        size_t capacity);

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_UI_CUE_H */
