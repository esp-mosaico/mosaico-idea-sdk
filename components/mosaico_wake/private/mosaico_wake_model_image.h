/* Validate the ESP-SR packed metadata before its unchecked allocating loader. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef bool (*mosaico_model_read_t)(const void *context, size_t offset,
                                     void *out, size_t bytes);
typedef bool (*mosaico_model_digest_t)(const void *context, size_t bytes,
                                       uint8_t sha256[32]);

static inline uint32_t mosaico_model_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline bool mosaico_wake_model_image_valid(mosaico_model_read_t read,
                                                 const void *context, size_t capacity)
{
    enum {
        COUNT_BYTES = 4,
        NAME_BYTES = 32,
        MODEL_RECORD_BYTES = NAME_BYTES + COUNT_BYTES,
        FILE_RECORD_BYTES = NAME_BYTES + 2 * COUNT_BYTES,
        MAX_MODELS = 32,
        MAX_FILES_PER_MODEL = 64,
    };
    uint8_t record[FILE_RECORD_BYTES];
    if (!read || capacity < COUNT_BYTES || !read(context, 0, record, COUNT_BYTES)) {
        return false;
    }
    const uint32_t models = mosaico_model_u32(record);
    if (!models || models > MAX_MODELS) {
        return false;
    }
    size_t cursor = COUNT_BYTES;
    size_t first_payload = capacity;
    for (uint32_t m = 0; m < models; ++m) {
        if (capacity - cursor < MODEL_RECORD_BYTES ||
            !read(context, cursor, record, MODEL_RECORD_BYTES) ||
            !record[0] || record[0] == UINT8_MAX) {
            return false;
        }
        const uint32_t files = mosaico_model_u32(record + NAME_BYTES);
        if (!files || files > MAX_FILES_PER_MODEL) {
            return false;
        }
        cursor += MODEL_RECORD_BYTES;
        for (uint32_t f = 0; f < files; ++f) {
            if (capacity - cursor < FILE_RECORD_BYTES ||
                !read(context, cursor, record, FILE_RECORD_BYTES) ||
                !record[0] || !memchr(record, 0, NAME_BYTES)) {
                return false;
            }
            const uint32_t offset = mosaico_model_u32(record + NAME_BYTES);
            const uint32_t size = mosaico_model_u32(record + NAME_BYTES + COUNT_BYTES);
            if (!size || offset > capacity || size > capacity - offset) {
                return false;
            }
            if (offset < first_payload) {
                first_payload = offset;
            }
            cursor += FILE_RECORD_BYTES;
        }
    }
    return cursor <= first_payload;
}

/* The seal stores a little-endian image size followed by its SHA-256. */
static inline bool mosaico_wake_model_image_verified(mosaico_model_read_t read,
        mosaico_model_digest_t digest, const void *context, size_t capacity,
        const uint8_t seal[36])
{
    const size_t image_size = mosaico_model_u32(seal);
    uint8_t sha256[32];
    return image_size <= capacity &&
           mosaico_wake_model_image_valid(read, context, image_size) &&
           digest(context, image_size, sha256) &&
           memcmp(sha256, seal + 4, sizeof sha256) == 0;
}
