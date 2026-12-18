#pragma once

#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Append formatted text while keeping the cursor inside the destination.
 * snprintf returns the length it wanted to write, so adding that value
 * directly can move a later write beyond the buffer after truncation. */
static inline void mosaico_text_append(char *dst, size_t capacity, size_t *used,
                                     const char *format, ...)
{
    if (dst == NULL || used == NULL || format == NULL || capacity == 0 ||
        *used >= capacity - 1u) {
        return;
    }

    const size_t available = capacity - *used;
    va_list args;
    va_start(args, format);
    int result = vsnprintf(dst + *used, available, format, args);
    va_end(args);
    if (result < 0) {
        return;
    }

    const size_t requested = (size_t)result;
    *used += requested < available ? requested : available - 1u;
}

/* Length (1-4) of the well-formed UTF-8 sequence at `s`, or 0 when it is
 * malformed: a stray continuation byte, an overlong form, a surrogate or a
 * code point above U+10FFFF (RFC 3629). Reading stops at the first byte that
 * fails, so it never passes the string's terminator. */
static inline size_t mosaico_utf8_sequence_length(const unsigned char *s)
{
    const unsigned char b0 = s[0];
    if (b0 <= 0x7fu) return 1;
    if (b0 >= 0xc2u && b0 <= 0xdfu) return (s[1] & 0xc0u) == 0x80u ? 2 : 0;
    if (b0 >= 0xe0u && b0 <= 0xefu) {
        const unsigned char b1 = s[1];
        if ((b1 & 0xc0u) != 0x80u || (b0 == 0xe0u && b1 < 0xa0u) ||
            (b0 == 0xedu && b1 >= 0xa0u)) {
            return 0;
        }
        return (s[2] & 0xc0u) == 0x80u ? 3 : 0;
    }
    if (b0 >= 0xf0u && b0 <= 0xf4u) {
        const unsigned char b1 = s[1];
        if ((b1 & 0xc0u) != 0x80u || (b0 == 0xf0u && b1 < 0x90u) ||
            (b0 == 0xf4u && b1 >= 0x90u) || (s[2] & 0xc0u) != 0x80u) {
            return 0;
        }
        return (s[3] & 0xc0u) == 0x80u ? 4 : 0;
    }
    return 0;
}

/* Code point of a sequence mosaico_utf8_sequence_length() accepted. */
static inline uint32_t mosaico_utf8_decode(const unsigned char *s, size_t unit)
{
    switch (unit) {
    case 1:
        return s[0];
    case 2:
        return ((uint32_t)(s[0] & 0x1fu) << 6) | (uint32_t)(s[1] & 0x3fu);
    case 3:
        return ((uint32_t)(s[0] & 0x0fu) << 12) |
               ((uint32_t)(s[1] & 0x3fu) << 6) | (uint32_t)(s[2] & 0x3fu);
    default:
        return ((uint32_t)(s[0] & 0x07u) << 18) |
               ((uint32_t)(s[1] & 0x3fu) << 12) |
               ((uint32_t)(s[2] & 0x3fu) << 6) | (uint32_t)(s[3] & 0x3fu);
    }
}

typedef bool (*mosaico_text_codepoint_supported_cb_t)(uint32_t codepoint,
                                                     const void *context);

/* Copy one-line UTF-8 for a concrete display font. Invalid input bytes use
 * '?', while valid code points absent from the font use the guaranteed UI
 * glyph '·'. The product/provider payload remains untouched; only the system
 * chrome's display copy is normalized. */
static inline size_t mosaico_text_copy_supported_utf8(
    char *dst, size_t capacity, const char *src,
    mosaico_text_codepoint_supported_cb_t supported, const void *context)
{
    static const unsigned char missing[] = {0xc2u, 0xb7u};
    size_t si = 0;
    size_t di = 0;

    if (dst == NULL || capacity == 0) return 0;
    dst[0] = '\0';
    if (src == NULL) return 0;

    while (src[si] != '\0') {
        const unsigned char *at = (const unsigned char *)src + si;
        const size_t unit = mosaico_utf8_sequence_length(at);
        const uint32_t codepoint = unit ? mosaico_utf8_decode(at, unit) : 0u;

        if (unit == 0u) {
            if (di + 1u >= capacity) break;
            dst[di++] = '?';
            si++;
            continue;
        }

        if (codepoint == '\n' || codepoint == '\r' || codepoint == '\t') {
            if (di + 1u >= capacity) break;
            dst[di++] = ' ';
            si += unit;
            continue;
        }
        if (codepoint < 0x20u || codepoint == 0x7fu) {
            si += unit;
            continue;
        }

        if (supported != NULL && !supported(codepoint, context)) {
            if (di + sizeof(missing) >= capacity) break;
            dst[di++] = (char)missing[0];
            dst[di++] = (char)missing[1];
            si += unit;
            continue;
        }

        if (di + unit >= capacity) break;
        for (size_t index = 0; index < unit; ++index) {
            dst[di++] = src[si + index];
        }
        si += unit;
    }

    dst[di] = '\0';
    return di;
}

/* Copy a sanitized single line and mark capacity truncation with U+2026.
 * Newline whitespace is flattened, controls are dropped and malformed bytes
 * become '?'. When the ellipsis needs room, remove complete UTF-8 code points
 * from the copied prefix rather than cutting through a continuation byte. */
static inline size_t mosaico_text_copy_line_ellipsis(
    char *dst, size_t capacity, const char *src)
{
    static const unsigned char ellipsis[] = {0xe2u, 0x80u, 0xa6u};
    size_t si = 0;
    size_t di = 0;
    bool previous_space = false;

    if (dst == NULL || capacity == 0) return 0;
    dst[0] = '\0';
    if (src == NULL) return 0;

    while (src[si] != '\0' && di + 1u < capacity) {
        const unsigned char lead = (unsigned char)src[si];
        if (lead == '\n' || lead == '\r' || lead == '\t') {
            if (!previous_space && di > 0) dst[di++] = ' ';
            previous_space = true;
            si++;
            continue;
        }
        if (lead < 0x20u || lead == 0x7fu) {
            si++;
            continue;
        }

        const size_t unit =
            mosaico_utf8_sequence_length((const unsigned char *)src + si);
        if (unit == 0u) {
            if (di + 1u >= capacity) break;
            dst[di++] = '?';
            previous_space = false;
            si++;
            continue;
        }
        if (di + unit >= capacity) break;
        for (size_t index = 0; index < unit; index++) {
            dst[di++] = src[si + index];
        }
        si += unit;
        previous_space = lead == ' ';
    }

    while (di > 0 && dst[di - 1u] == ' ') di--;
    if (src[si] != '\0' && capacity >= sizeof(ellipsis) + 1u) {
        while (di > 0 && capacity - di <= sizeof(ellipsis)) {
            do {
                di--;
            } while (di > 0 &&
                     ((unsigned char)dst[di] & 0xc0u) == 0x80u);
        }
        while (di > 0 && dst[di - 1u] == ' ') di--;
        if (capacity - di > sizeof(ellipsis)) {
            for (size_t index = 0; index < sizeof(ellipsis); index++) {
                dst[di++] = (char)ellipsis[index];
            }
        }
    }
    dst[di] = '\0';
    return di;
}
