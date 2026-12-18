/* Owns: the system UI cues' offset-addressable PCM table.
 * Tested by: ui_cue_renderer (compiles it), ui_cue_assets_current (its
 * generated table). */
/**
 * Shared system UI cue renderer.
 *
 * All fourteen cues are reviewed CC0 recordings compiled into flash as
 * canonical 16 kHz mono PCM16: the eight high-frequency interaction cues are
 * Kenney UI Audio, and the six product-semantic cues are the UI SFX "Soft"
 * family (trimmed to short earcons on the PC). The table is stateless and
 * offset-addressable, so the board can mix any cue into a fixed 20 ms
 * product-stream period without allocating or decoding in the real-time audio
 * path.
 */
#include "mosaico_ui_cue.h"

#include <stdbool.h>
#include <string.h>

typedef struct {
  uint32_t offset;
  uint32_t sample_count;
} ui_cue_asset_t;

/* The generated table is a full MOSAICO_UI_CUE_COUNT array of designated
 * initializers. A changed enum count must fail at compile time rather than
 * silently attach a sound to the wrong interaction. */
_Static_assert(MOSAICO_UI_CUE_COUNT == 14,
               "precompiled UI cue table count changed");
#include "mosaico_ui_cue_assets.inc"

static const char *const CUE_NAMES[MOSAICO_UI_CUE_COUNT] = {
  [MOSAICO_UI_CUE_TAP] = "tap",
  [MOSAICO_UI_CUE_KEY] = "key",
  [MOSAICO_UI_CUE_MODE_NEXT] = "mode-next",
  [MOSAICO_UI_CUE_MODE_PREV] = "mode-prev",
  [MOSAICO_UI_CUE_STYLE] = "style",
  [MOSAICO_UI_CUE_PANEL_OPEN] = "panel-open",
  [MOSAICO_UI_CUE_PANEL_CLOSE] = "panel-close",
  [MOSAICO_UI_CUE_VOL] = "vol",
  [MOSAICO_UI_CUE_CONFIRM] = "confirm",
  [MOSAICO_UI_CUE_ERROR] = "error",
  [MOSAICO_UI_CUE_VOICE_BEGIN] = "voice-begin",
  [MOSAICO_UI_CUE_VOICE_END] = "voice-end",
  [MOSAICO_UI_CUE_WAKE] = "wake",
  [MOSAICO_UI_CUE_BOOT] = "boot",
};

static const ui_cue_asset_t *precompiled_asset(mosaico_ui_cue_t cue)
{
  if ((unsigned)cue >= (unsigned)MOSAICO_UI_CUE_COUNT) return NULL;
  return &k_ui_cue_precompiled_assets[cue];
}

const int16_t *mosaico_ui_cue_pcm(mosaico_ui_cue_t cue, size_t *sample_count)
{
  if (sample_count != NULL) *sample_count = 0;
  const ui_cue_asset_t *asset = precompiled_asset(cue);
  if (asset == NULL || asset->sample_count == 0) return NULL;
  if (sample_count != NULL) *sample_count = asset->sample_count;
  return k_ui_cue_precompiled_pcm + asset->offset;
}

static size_t scale_sample_count(size_t canonical_count,
                                 uint32_t sample_rate_hz)
{
  if (sample_rate_hz == 0) return 0;
  const uint64_t scaled =
      (uint64_t)canonical_count * sample_rate_hz /
      MOSAICO_UI_CUE_SAMPLE_RATE_HZ;
  return scaled <= SIZE_MAX ? (size_t)scaled : 0;
}

size_t mosaico_ui_cue_total_samples(mosaico_ui_cue_t cue, uint32_t sample_rate_hz)
{
  if (sample_rate_hz == 0) return 0;
  const ui_cue_asset_t *asset = precompiled_asset(cue);
  if (asset == NULL) return 0;
  return scale_sample_count(asset->sample_count, sample_rate_hz);
}

const char *mosaico_ui_cue_name(mosaico_ui_cue_t cue)
{
  if ((unsigned)cue >= (unsigned)MOSAICO_UI_CUE_COUNT ||
      CUE_NAMES[cue] == NULL) {
    return "unknown";
  }
  return CUE_NAMES[cue];
}

/* Linear resampling from the canonical 16 kHz flash PCM to an arbitrary output
 * rate, addressed by output sample index and therefore stateless. */
static int32_t asset_sample(const ui_cue_asset_t *asset,
                            uint32_t sample_rate_hz, size_t sample_index)
{
  const int16_t *pcm = k_ui_cue_precompiled_pcm + asset->offset;
  if (sample_rate_hz == MOSAICO_UI_CUE_SAMPLE_RATE_HZ) {
    return pcm[sample_index];
  }

  const uint64_t position =
      (uint64_t)sample_index * MOSAICO_UI_CUE_SAMPLE_RATE_HZ;
  const size_t source_index = (size_t)(position / sample_rate_hz);
  const uint32_t fraction = (uint32_t)(position % sample_rate_hz);
  if (source_index >= asset->sample_count) return 0;
  const int32_t first = pcm[source_index];
  const int32_t second = source_index + 1u < asset->sample_count
                             ? pcm[source_index + 1u]
                             : first;
  int64_t numerator = (int64_t)first * sample_rate_hz +
                      (int64_t)(second - first) * fraction;
  numerator += numerator >= 0 ? sample_rate_hz / 2u
                              : -(int64_t)(sample_rate_hz / 2u);
  return (int32_t)(numerator / sample_rate_hz);
}

size_t mosaico_ui_cue_render(mosaico_ui_cue_t cue, uint32_t sample_rate_hz,
                           size_t sample_offset, int16_t *out,
                           size_t capacity)
{
  if (out == NULL || sample_rate_hz == 0) return 0;
  const ui_cue_asset_t *asset = precompiled_asset(cue);
  if (asset == NULL) return 0;
  const size_t total = scale_sample_count(asset->sample_count, sample_rate_hz);
  if (sample_offset >= total) return 0;
  size_t count = total - sample_offset;
  if (count > capacity) count = capacity;

  if (sample_rate_hz == MOSAICO_UI_CUE_SAMPLE_RATE_HZ) {
    memcpy(out, k_ui_cue_precompiled_pcm + asset->offset + sample_offset,
           count * sizeof(*out));
    return count;
  }
  for (size_t i = 0; i < count; i++) {
    out[i] = (int16_t)asset_sample(asset, sample_rate_hz, sample_offset + i);
  }
  return count;
}

size_t mosaico_ui_cue_mix(mosaico_ui_cue_t cue, uint32_t sample_rate_hz,
                        size_t sample_offset, int16_t *inout,
                        size_t capacity)
{
  if (inout == NULL || sample_rate_hz == 0) return 0;
  const ui_cue_asset_t *asset = precompiled_asset(cue);
  if (asset == NULL) return 0;
  const size_t total = scale_sample_count(asset->sample_count, sample_rate_hz);
  if (sample_offset >= total) return 0;
  size_t count = total - sample_offset;
  if (count > capacity) count = capacity;

  for (size_t i = 0; i < count; i++) {
    const int32_t cue_value =
        asset_sample(asset, sample_rate_hz, sample_offset + i);
    int32_t mixed = (int32_t)inout[i] + cue_value;
    if (mixed > INT16_MAX) mixed = INT16_MAX;
    if (mixed < INT16_MIN) mixed = INT16_MIN;
    inout[i] = (int16_t)mixed;
  }
  return count;
}
