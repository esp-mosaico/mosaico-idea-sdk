/** Public layout contract for Flash-mapped Mosaico animation strips. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_ANIM_STRIP_MAGIC 0x4D4E4156u
#define MOSAICO_ANIM_STRIP_VERSION 1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t format;      /* 0 = I8, 1 = RGB565, 2 = RGB565A8 */
    uint16_t width;
    uint16_t height;
    uint16_t frame_count;
    uint16_t frame_ms;
    uint32_t palette_bytes;
    uint32_t frame_bytes;
} mosaico_anim_strip_header_t;

static inline bool mosaico_anim_strip_valid(const void *data, size_t size)
{
    const mosaico_anim_strip_header_t *header =
        (const mosaico_anim_strip_header_t *)data;
    if (data == NULL || size < sizeof(*header) ||
            header->magic != MOSAICO_ANIM_STRIP_MAGIC ||
            header->version != MOSAICO_ANIM_STRIP_VERSION ||
            header->format > 2u || header->width == 0u ||
            header->height == 0u || header->frame_count == 0u ||
            header->frame_ms < 10u || header->frame_ms > 10000u ||
            (size_t)header->palette_bytes + (size_t)header->frame_bytes <
                (size_t)header->palette_bytes) {
        return false;
    }
    if ((size_t)header->width > SIZE_MAX / (size_t)header->height) {
        return false;
    }
    const size_t pixels = (size_t)header->width * header->height;
    size_t expected_frame_bytes = pixels;
    uint32_t expected_palette_bytes = 1024u;
    if (header->format == 1u) {
        if (pixels > SIZE_MAX / 2u) return false;
        expected_frame_bytes = pixels * 2u;
        expected_palette_bytes = 0u;
    } else if (header->format == 2u) {
        if (pixels > SIZE_MAX / 3u) return false;
        expected_frame_bytes = pixels * 3u;
        expected_palette_bytes = 0u;
    }
    if (header->palette_bytes != expected_palette_bytes ||
            (size_t)header->frame_bytes != expected_frame_bytes) {
        return false;
    }
    const size_t block =
        (size_t)header->palette_bytes + header->frame_bytes;
    return block > 0u &&
           header->frame_count <= (size - sizeof(*header)) / block;
}

/**
 * One frame of a mapped strip. Every frame block stores its palette (I8 only:
 * 256 BGRA8888 entries) and then its pixels, contiguously, so the returned
 * pointer points straight into Flash and no staging buffer is required.
 * `out_bytes` (optional) receives the block's size. NULL for an invalid strip
 * or frame.
 */
static inline const uint8_t *mosaico_anim_strip_frame(const void *data, size_t size,
                                                      uint16_t frame, size_t *out_bytes)
{
    const mosaico_anim_strip_header_t *header =
        (const mosaico_anim_strip_header_t *)data;
    if (!mosaico_anim_strip_valid(data, size) || frame >= header->frame_count) {
        return NULL;
    }
    const size_t block =
        (size_t)header->palette_bytes + header->frame_bytes;
    if (out_bytes != NULL) *out_bytes = block;
    return (const uint8_t *)data + sizeof(*header) + block * frame;
}

#ifdef __cplusplus
}
#endif
