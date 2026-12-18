#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mosaico_state_store.h"

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fprintf(stderr, "check failed at %s:%d: %s\n",                 \
                    __FILE__, __LINE__, #condition);                         \
            return false;                                                    \
        }                                                                    \
    } while (0)

enum {
    MODE_OFFSET = 4,
    STYLE_OFFSET = 5,
    BRIGHTNESS_OFFSET = STYLE_OFFSET + MOSAICO_SPEC_MAX_MODES,
    VOLUME_OFFSET,
    ONBOARDED_OFFSET,
    SKIP_NEXT_OFFSET,
    FLAGS_OFFSET,
};

static void put_magic(mosaico_state_blob_t *blob, unsigned version)
{
    memset(blob, 0, sizeof(*blob));
    blob->bytes[0] = 'V';
    blob->bytes[1] = 'C';
    blob->bytes[2] = 'B';
    blob->bytes[3] = (uint8_t)('0' + version);
}

static bool test_vcb6_round_trip(void)
{
    mosaico_state_t source = {
        .mode = 3,
        .style = { 1, 2, 3, 4, 5, 6 },
        .bri = 72,
        .vol = 63,
        .onboarded = true,
        .skip_next = true,
        .sounds = false,
        .off_reason = MOSAICO_OFF_REASON_IDLE,
    .speaker_muted = true,
    .haptic_feedback = false,
    .lang_en = true,
        .idle_sleep_minutes = 5,
    };
    mosaico_state_blob_t blob;
    CHECK(mosaico_state_blob_encode(&blob, &source));
    CHECK(memcmp(blob.bytes, "VCB6", 4) == 0);
    CHECK(blob.bytes[FLAGS_OFFSET] == ((1u << 2) | (1u << 3)));
    CHECK(blob.bytes[FLAGS_OFFSET + 1u] == 5u);

    mosaico_state_t decoded = { .off_reason = MOSAICO_OFF_REASON_SYSTEM };
    CHECK(mosaico_state_blob_decode(&decoded, blob.bytes, sizeof(blob.bytes)) ==
          MOSAICO_STATE_BLOB_CURRENT);
    CHECK(decoded.mode == source.mode);
    CHECK(memcmp(decoded.style, source.style, sizeof(source.style)) == 0);
    CHECK(decoded.bri == source.bri && decoded.vol == source.vol);
    CHECK(decoded.onboarded && decoded.skip_next);
    CHECK(!decoded.sounds && decoded.speaker_muted);
    CHECK(!decoded.haptic_feedback);
    CHECK(decoded.lang_en);
    CHECK(decoded.idle_sleep_minutes == 5u);
    source.idle_sleep_minutes = 255u;
    CHECK(mosaico_state_blob_encode(&blob, &source));
    CHECK(mosaico_state_blob_decode(&decoded, blob.bytes, sizeof(blob.bytes)) ==
          MOSAICO_STATE_BLOB_CURRENT);
    CHECK(decoded.idle_sleep_minutes == 255u);
    source.idle_sleep_minutes = 10u;
    CHECK(mosaico_state_blob_encode(&blob, &source));
    CHECK(blob.bytes[FLAGS_OFFSET + 1u] == 10u);
    CHECK(mosaico_state_blob_decode(&decoded, blob.bytes, sizeof(blob.bytes)) ==
          MOSAICO_STATE_BLOB_CURRENT);
    CHECK(decoded.idle_sleep_minutes == 10u);
    source.lang_en = false;
    CHECK(mosaico_state_blob_encode(&blob, &source));
    CHECK(mosaico_state_blob_decode(&decoded, blob.bytes, sizeof(blob.bytes)) ==
          MOSAICO_STATE_BLOB_CURRENT);
    CHECK(!decoded.lang_en);
    /* Transient fields are not part of the blob. */
    CHECK(decoded.off_reason == MOSAICO_OFF_REASON_SYSTEM);
    return true;
}

static bool test_vcb4_zero_volume_migration(void)
{
    mosaico_state_blob_t blob;
    put_magic(&blob, 4);
    blob.bytes[MODE_OFFSET] = 2;
    blob.bytes[STYLE_OFFSET + 1] = 3;
    blob.bytes[BRIGHTNESS_OFFSET] = 61;
    blob.bytes[VOLUME_OFFSET] = 0;
    blob.bytes[ONBOARDED_OFFSET] = 1;
    blob.bytes[SKIP_NEXT_OFFSET] = 1;
    blob.bytes[FLAGS_OFFSET] = 0;

    mosaico_state_t state = { .haptic_feedback = false, .lang_en = true };
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes) - 1u) ==
          MOSAICO_STATE_BLOB_MIGRATED);
    CHECK(state.mode == 2 && state.style[1] == 3);
    CHECK(state.bri == 61 && state.vol == MOSAICO_SPEC_VOL_DEFAULT);
    CHECK(state.speaker_muted);
    CHECK(!state.sounds && state.haptic_feedback);
    CHECK(!state.lang_en);
    CHECK(state.onboarded && state.skip_next);
    return true;
}

static bool test_vcb5_sleep_default_migration(void)
{
    mosaico_state_blob_t blob;
    put_magic(&blob, 5);
    blob.bytes[BRIGHTNESS_OFFSET] = 80;
    blob.bytes[VOLUME_OFFSET] = 45;
    blob.bytes[FLAGS_OFFSET] = (1u << 0) | (1u << 1);
    blob.bytes[FLAGS_OFFSET + 1u] = 99u;
    mosaico_state_t state = { .idle_sleep_minutes = 255u };
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes) - 1u) ==
          MOSAICO_STATE_BLOB_MIGRATED);
    CHECK(state.idle_sleep_minutes == 0u);
    CHECK(state.sounds && state.haptic_feedback);
    return true;
}

static bool test_legacy_version_rules(void)
{
    mosaico_state_blob_t blob;
    mosaico_state_t state;

    put_magic(&blob, 3);
    blob.bytes[BRIGHTNESS_OFFSET] = 80;
    blob.bytes[VOLUME_OFFSET] = 75;
    blob.bytes[SKIP_NEXT_OFFSET] = 1;
    blob.bytes[FLAGS_OFFSET] = 0xff;
    memset(&state, 0, sizeof(state));
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes) - 1u) ==
          MOSAICO_STATE_BLOB_MIGRATED);
    CHECK(state.skip_next && state.sounds && state.haptic_feedback);
    CHECK(!state.speaker_muted && state.vol == 75);

    put_magic(&blob, 2);
    blob.bytes[BRIGHTNESS_OFFSET] = 80;
    blob.bytes[VOLUME_OFFSET] = 75;
    blob.bytes[SKIP_NEXT_OFFSET] = 1;
    memset(&state, 0, sizeof(state));
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes) - 1u) ==
          MOSAICO_STATE_BLOB_MIGRATED);
    CHECK(!state.skip_next && state.sounds && state.haptic_feedback);

    put_magic(&blob, 1);
    blob.bytes[BRIGHTNESS_OFFSET] = 70;
    blob.bytes[VOLUME_OFFSET] = 50;
    blob.bytes[SKIP_NEXT_OFFSET] = 1;
    memset(&state, 0, sizeof(state));
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes) - 1u) ==
          MOSAICO_STATE_BLOB_MIGRATED);
    CHECK(state.bri == MOSAICO_SPEC_BRI_MAX && !state.skip_next);
    return true;
}

static bool test_current_normalization_and_invalid_atomicity(void)
{
    CHECK(MOSAICO_SPEC_BRI_MIN == 10);
    mosaico_state_blob_t blob;
    put_magic(&blob, 6);
    blob.bytes[BRIGHTNESS_OFFSET] = 1;
    blob.bytes[VOLUME_OFFSET] = 0;
    blob.bytes[FLAGS_OFFSET] = (1u << 0) | (1u << 1) | 0xf0u;
    mosaico_state_t state = { .mode = 4, .off_reason = MOSAICO_OFF_REASON_SYSTEM };
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes)) ==
          MOSAICO_STATE_BLOB_MIGRATED);
    CHECK(state.bri == MOSAICO_SPEC_BRI_MIN &&
          state.vol == MOSAICO_SPEC_VOL_DEFAULT);
    CHECK(state.speaker_muted && state.sounds && state.haptic_feedback);
    CHECK(state.idle_sleep_minutes == 0u);
    CHECK(state.off_reason == MOSAICO_OFF_REASON_SYSTEM);

    mosaico_state_t before = state;
    blob.bytes[0] = 'X';
    CHECK(mosaico_state_blob_decode(&state, blob.bytes, sizeof(blob.bytes)) ==
          MOSAICO_STATE_BLOB_INVALID);
    CHECK(memcmp(&state, &before, sizeof(state)) == 0);
    CHECK(mosaico_state_blob_decode(&state, blob.bytes,
                                  sizeof(blob.bytes) - 1u) ==
          MOSAICO_STATE_BLOB_INVALID);
    CHECK(memcmp(&state, &before, sizeof(state)) == 0);
    return true;
}

int main(void)
{
    if (!test_vcb6_round_trip() || !test_vcb4_zero_volume_migration() ||
        !test_vcb5_sleep_default_migration() ||
        !test_legacy_version_rules() ||
        !test_current_normalization_and_invalid_atomicity()) {
        return 1;
    }
    puts("state-store codec tests passed");
    return 0;
}
