/* Owns: the codec of the runtime's persisted state, the versioned NVS blob
 * (mosaico_state_store.h); board_store.c is the store.
 * Tested by: state_store_codec (compiles it), board_source_contracts. */
#include "mosaico_state_store.h"

#include <string.h>

#define MOSAICO_BLOB1_MAGIC 0x31424356u
#define MOSAICO_BLOB2_MAGIC 0x32424356u
#define MOSAICO_BLOB3_MAGIC 0x33424356u
#define MOSAICO_BLOB4_MAGIC 0x34424356u
#define MOSAICO_BLOB5_MAGIC 0x35424356u
#define MOSAICO_BLOB6_MAGIC 0x36424356u

#define MOSAICO_BLOB5_FLAG_SOUNDS  (1u << 0)
#define MOSAICO_BLOB5_FLAG_HAPTICS (1u << 1)
#define MOSAICO_BLOB5_FLAG_MUTED   (1u << 2)
#define MOSAICO_BLOB5_FLAG_ENGLISH (1u << 3)
#define MOSAICO_BLOB5_KNOWN_FLAGS  (MOSAICO_BLOB5_FLAG_SOUNDS | MOSAICO_BLOB5_FLAG_HAPTICS | \
                           MOSAICO_BLOB5_FLAG_MUTED | MOSAICO_BLOB5_FLAG_ENGLISH)
enum {
    BLOB_MAGIC_OFFSET = 0,
    BLOB_MODE_OFFSET = 4,
    BLOB_STYLE_OFFSET = 5,
    BLOB_BRIGHTNESS_OFFSET = BLOB_STYLE_OFFSET + MOSAICO_SPEC_MAX_MODES,
    BLOB_VOLUME_OFFSET,
    BLOB_ONBOARDED_OFFSET,
    BLOB_SKIP_NEXT_OFFSET,
    BLOB_FLAGS_OFFSET,
    BLOB_SLEEP_OFFSET,
};

_Static_assert(BLOB_SLEEP_OFFSET + 1u == MOSAICO_STATE_BLOB_SIZE,
               "state blob layout requires review after MOSAICO_SPEC_MAX_MODES change");
_Static_assert(sizeof(mosaico_state_blob_t) == MOSAICO_STATE_BLOB_SIZE,
               "state blob wrapper must not add padding");

static uint32_t read_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static void write_le32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint8_t clamp_u8(uint8_t value, uint8_t low, uint8_t high)
{
    return value < low ? low : (value > high ? high : value);
}

bool mosaico_state_blob_encode(mosaico_state_blob_t *out,
                             const mosaico_state_t *state)
{
    if (out == NULL || state == NULL) return false;

    memset(out, 0, sizeof(*out));
    write_le32(&out->bytes[BLOB_MAGIC_OFFSET], MOSAICO_BLOB6_MAGIC);
    out->bytes[BLOB_MODE_OFFSET] = state->mode;
    memcpy(&out->bytes[BLOB_STYLE_OFFSET], state->style, MOSAICO_SPEC_MAX_MODES);
    out->bytes[BLOB_BRIGHTNESS_OFFSET] =
        clamp_u8(state->bri, MOSAICO_SPEC_BRI_MIN, MOSAICO_SPEC_BRI_MAX);
    /* The v5 blob stores the configured non-zero volume. Mute is independent
     * flag, so unmuting can restore the user's previous level. */
    out->bytes[BLOB_VOLUME_OFFSET] =
        state->vol == 0 ? MOSAICO_SPEC_VOL_DEFAULT
                        : clamp_u8(state->vol, 1u, MOSAICO_SPEC_VOL_MAX);
    out->bytes[BLOB_ONBOARDED_OFFSET] = state->onboarded ? 1u : 0u;
    out->bytes[BLOB_SKIP_NEXT_OFFSET] = state->skip_next ? 1u : 0u;
    out->bytes[BLOB_FLAGS_OFFSET] =
        (state->sounds ? MOSAICO_BLOB5_FLAG_SOUNDS : 0u) |
        (state->haptic_feedback ? MOSAICO_BLOB5_FLAG_HAPTICS : 0u) |
        (state->speaker_muted ? MOSAICO_BLOB5_FLAG_MUTED : 0u) |
        (state->lang_en ? MOSAICO_BLOB5_FLAG_ENGLISH : 0u);
    const uint8_t sleep = state->idle_sleep_minutes;
    out->bytes[BLOB_SLEEP_OFFSET] =
        sleep == 1u || sleep == 2u || sleep == 5u || sleep == 10u || sleep == 15u ||
        sleep == 30u || sleep == 255u ? sleep : 0u;
    return true;
}

mosaico_state_blob_status_t mosaico_state_blob_decode(
    mosaico_state_t *inout, const void *blob, size_t blob_size)
{
    if (inout == NULL || blob == NULL ||
        (blob_size != MOSAICO_STATE_BLOB_SIZE && blob_size != MOSAICO_STATE_BLOB_SIZE - 1u)) {
        return MOSAICO_STATE_BLOB_INVALID;
    }

    const uint8_t *bytes = blob;
    const uint32_t magic = read_le32(&bytes[BLOB_MAGIC_OFFSET]);
    if (magic != MOSAICO_BLOB1_MAGIC && magic != MOSAICO_BLOB2_MAGIC &&
        magic != MOSAICO_BLOB3_MAGIC && magic != MOSAICO_BLOB4_MAGIC &&
        magic != MOSAICO_BLOB5_MAGIC && magic != MOSAICO_BLOB6_MAGIC) {
        return MOSAICO_STATE_BLOB_INVALID;
    }
    if ((magic == MOSAICO_BLOB6_MAGIC) != (blob_size == MOSAICO_STATE_BLOB_SIZE))
        return MOSAICO_STATE_BLOB_INVALID;

    bool rewrite = magic != MOSAICO_BLOB6_MAGIC;
    mosaico_state_t decoded = *inout;
    /* Blobs before v5 have no language flag and retain the Chinese default. */
    decoded.lang_en = (magic == MOSAICO_BLOB5_MAGIC ||
                       magic == MOSAICO_BLOB6_MAGIC) &&
        (bytes[BLOB_FLAGS_OFFSET] & MOSAICO_BLOB5_FLAG_ENGLISH) != 0u;
    decoded.mode = bytes[BLOB_MODE_OFFSET];
    memcpy(decoded.style, &bytes[BLOB_STYLE_OFFSET], MOSAICO_SPEC_MAX_MODES);

    const uint8_t raw_brightness = bytes[BLOB_BRIGHTNESS_OFFSET];
    decoded.bri = magic == MOSAICO_BLOB1_MAGIC
        ? MOSAICO_SPEC_BRI_MAX
        : clamp_u8(raw_brightness, MOSAICO_SPEC_BRI_MIN, MOSAICO_SPEC_BRI_MAX);
    if (magic != MOSAICO_BLOB1_MAGIC && decoded.bri != raw_brightness) rewrite = true;

    const uint8_t raw_volume = bytes[BLOB_VOLUME_OFFSET];
    if (raw_volume == 0u) {
        /* Older versions represented mute as volume zero and consequently
         * lost the restore level. Use the product default for that migration. */
        decoded.vol = MOSAICO_SPEC_VOL_DEFAULT;
        decoded.speaker_muted = true;
        rewrite = true;
    } else {
        decoded.vol = clamp_u8(raw_volume, 1u, MOSAICO_SPEC_VOL_MAX);
        if (decoded.vol != raw_volume) rewrite = true;
        decoded.speaker_muted = (magic == MOSAICO_BLOB5_MAGIC ||
                                 magic == MOSAICO_BLOB6_MAGIC) &&
            (bytes[BLOB_FLAGS_OFFSET] & MOSAICO_BLOB5_FLAG_MUTED) != 0u;
    }

    decoded.onboarded = bytes[BLOB_ONBOARDED_OFFSET] != 0u;
    if (bytes[BLOB_ONBOARDED_OFFSET] > 1u) rewrite = true;

    if (magic == MOSAICO_BLOB1_MAGIC || magic == MOSAICO_BLOB2_MAGIC) {
        decoded.skip_next = false;
    } else {
        decoded.skip_next = bytes[BLOB_SKIP_NEXT_OFFSET] != 0u;
        if (bytes[BLOB_SKIP_NEXT_OFFSET] > 1u) rewrite = true;
    }

    if (magic == MOSAICO_BLOB5_MAGIC || magic == MOSAICO_BLOB6_MAGIC) {
        const uint8_t flags = bytes[BLOB_FLAGS_OFFSET];
        decoded.sounds = (flags & MOSAICO_BLOB5_FLAG_SOUNDS) != 0u;
        decoded.haptic_feedback = (flags & MOSAICO_BLOB5_FLAG_HAPTICS) != 0u;
        if ((flags & (uint8_t)~MOSAICO_BLOB5_KNOWN_FLAGS) != 0u) rewrite = true;
    } else {
        decoded.sounds = magic != MOSAICO_BLOB4_MAGIC ||
                         bytes[BLOB_FLAGS_OFFSET] != 0u;
        decoded.haptic_feedback = true;
    }

    decoded.idle_sleep_minutes = 0u;
    if (magic == MOSAICO_BLOB6_MAGIC) {
        const uint8_t sleep = bytes[BLOB_SLEEP_OFFSET];
        if (sleep == 1u || sleep == 2u || sleep == 5u || sleep == 10u || sleep == 15u ||
            sleep == 30u || sleep == 255u)
            decoded.idle_sleep_minutes = sleep;
        else if (sleep != 0u) rewrite = true;
    }

    *inout = decoded;
    return rewrite ? MOSAICO_STATE_BLOB_MIGRATED
                   : MOSAICO_STATE_BLOB_CURRENT;
}
