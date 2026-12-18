/**
 * Portable codec for the fixed-size Mosaico system-state blob.
 *
 * Device NVS and the desktop simulator must use this codec instead of
 * duplicating version migration rules. The byte layout is intentionally
 * versioned and accepts every previously shipped VCB version.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mosaico_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_STATE_BLOB_SIZE 17u

typedef struct {
    uint8_t bytes[MOSAICO_STATE_BLOB_SIZE];
} mosaico_state_blob_t;

typedef enum {
    MOSAICO_STATE_BLOB_INVALID = 0,
    MOSAICO_STATE_BLOB_CURRENT,
    MOSAICO_STATE_BLOB_MIGRATED,
} mosaico_state_blob_status_t;

/** Encode the persisted subset as v6, including the idle-sleep preference. */
bool mosaico_state_blob_encode(mosaico_state_blob_t *out,
                             const mosaico_state_t *state);

/**
 * Decode blob versions 1 through 6 without changing transient runtime fields.
 * Invalid input leaves inout untouched. MIGRATED means the caller should
 * persist a fresh v6 blob when practical.
 */
mosaico_state_blob_status_t mosaico_state_blob_decode(
    mosaico_state_t *inout, const void *blob, size_t blob_size);

#ifdef __cplusplus
}
#endif
