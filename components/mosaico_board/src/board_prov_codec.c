/* Owns: the provisioning portal's pure codec.
 * Tested by: provisioning_codec (sim/test_prov_codec.c compiles it). */
/**
 * board_prov_codec.c -- the provisioning portal's pure codec.
 *
 * Form (URL) decoding, JSON string escaping and the credential JSON parser,
 * with the UTF-8 and Wi-Fi credential checks they share. It calls no ESP-IDF,
 * lwIP or RTOS API, so sim/test_prov_codec.c builds this file as is on the
 * host. The HTTP handlers that use it live in board_prov_http.c.
 */
#include "board_prov_codec.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t valid_utf8_sequence(const uint8_t *bytes, size_t remaining);

static bool utf8_is_valid(const char *value, size_t len)
{
    for (size_t offset = 0; offset < len;) {
        size_t sequence = valid_utf8_sequence(
                (const uint8_t *)value + offset, len - offset);
        if (sequence == 0) return false;
        offset += sequence;
    }
    return true;
}

bool board_prov_ssid_is_valid(const char *ssid, size_t len)
{
    if (len == 0 || len > PROV_SSID_MAX || !utf8_is_valid(ssid, len)) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)ssid[i] >= 0x80 ||
            !isspace((unsigned char)ssid[i])) {
            return true;
        }
    }
    return false;
}

static form_value_result_t url_decode(const char *src, size_t src_len,
                                      char *dst, size_t dst_size, size_t *decoded_len)
{
    size_t out = 0;
    for (size_t i = 0; i < src_len; i++) {
        unsigned char value;
        if (src[i] == '+') {
            value = ' ';
        } else if (src[i] == '%') {
            if (i + 2 >= src_len) return FORM_VALUE_INVALID;
            int high = hex_value(src[i + 1]);
            int low = hex_value(src[i + 2]);
            if (high < 0 || low < 0) return FORM_VALUE_INVALID;
            value = (unsigned char)((high << 4) | low);
            i += 2;
        } else {
            value = (unsigned char)src[i];
        }

        /* NUL cannot be represented by esp_wifi's credential structures. */
        if (value == 0) return FORM_VALUE_INVALID;
        if (out + 1 >= dst_size) return FORM_VALUE_TOO_LONG;
        dst[out++] = (char)value;
    }
    dst[out] = '\0';
    if (decoded_len) *decoded_len = out;
    return FORM_VALUE_OK;
}

form_value_result_t board_prov_form_get_value(const char *body, const char *key,
                                              char *out, size_t out_size,
                                              size_t *out_len)
{
    const size_t key_len = strlen(key);
    const char *cursor = body;
    bool found = false;
    form_value_result_t result = FORM_VALUE_MISSING;

    while (*cursor) {
        const char *end = strchr(cursor, '&');
        if (!end) end = cursor + strlen(cursor);
        const char *equals = memchr(cursor, '=', (size_t)(end - cursor));
        if (equals && (size_t)(equals - cursor) == key_len &&
            memcmp(cursor, key, key_len) == 0) {
            if (found) return FORM_VALUE_DUPLICATE;
            found = true;
            result = url_decode(equals + 1, (size_t)(end - equals - 1),
                                out, out_size, out_len);
            if (result != FORM_VALUE_OK) return result;
        }
        cursor = *end ? end + 1 : end;
    }
    return found ? result : FORM_VALUE_MISSING;
}

bool board_prov_password_is_valid(const char *password, size_t len)
{
    if (len == 0) return true;
    if (len < 8 || len > PROV_PASSWORD_MAX) return false;
    if (len != PROV_PASSWORD_MAX) return utf8_is_valid(password, len);

    /* A 64-byte WPA key is the hexadecimal PSK form, not a passphrase. */
    for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)password[i])) return false;
    }
    return true;
}

bool board_prov_json_append_format(char *buffer, size_t capacity, size_t *used,
                                   const char *format, ...)
{
    if (*used >= capacity) return false;
    va_list args;
    va_start(args, format);
    int written = vsnprintf(buffer + *used, capacity - *used, format, args);
    va_end(args);
    if (written < 0 || (size_t)written >= capacity - *used) return false;
    *used += (size_t)written;
    return true;
}

static size_t valid_utf8_sequence(const uint8_t *bytes, size_t remaining)
{
    if (remaining == 0) return 0;
    uint8_t first = bytes[0];
    if (first < 0x80) return 1;
    if (first >= 0xC2 && first <= 0xDF && remaining >= 2 &&
        (bytes[1] & 0xC0) == 0x80) {
        return 2;
    }
    if (first >= 0xE0 && first <= 0xEF && remaining >= 3 &&
        (bytes[1] & 0xC0) == 0x80 && (bytes[2] & 0xC0) == 0x80 &&
        !(first == 0xE0 && bytes[1] < 0xA0) &&
        !(first == 0xED && bytes[1] >= 0xA0)) {
        return 3;
    }
    if (first >= 0xF0 && first <= 0xF4 && remaining >= 4 &&
        (bytes[1] & 0xC0) == 0x80 && (bytes[2] & 0xC0) == 0x80 &&
        (bytes[3] & 0xC0) == 0x80 &&
        !(first == 0xF0 && bytes[1] < 0x90) &&
        !(first == 0xF4 && bytes[1] >= 0x90)) {
        return 4;
    }
    return 0;
}

bool board_prov_json_append_string(char *buffer, size_t capacity, size_t *used,
                                   const uint8_t *value, size_t value_len)
{
    if (!board_prov_json_append_format(buffer, capacity, used, "\"")) return false;
    for (size_t i = 0; i < value_len;) {
        uint8_t byte = value[i];
        if (byte == '"' || byte == '\\') {
            if (!board_prov_json_append_format(buffer, capacity, used,
                                               "\\%c", byte)) return false;
            i++;
        } else if (byte == '\b' || byte == '\f' || byte == '\n' ||
                   byte == '\r' || byte == '\t') {
            static const char escapes[] = "bfnrt";
            static const char controls[] = "\b\f\n\r\t";
            const char *position = memchr(controls, byte, sizeof(controls) - 1);
            if (!position ||
                !board_prov_json_append_format(buffer, capacity, used, "\\%c",
                                               escapes[position - controls])) {
                return false;
            }
            i++;
        } else if (byte < 0x20) {
            if (!board_prov_json_append_format(buffer, capacity, used,
                                               "\\u%04x", byte)) return false;
            i++;
        } else if (byte < 0x80) {
            if (!board_prov_json_append_format(buffer, capacity, used,
                                               "%c", byte)) return false;
            i++;
        } else {
            size_t sequence = valid_utf8_sequence(value + i, value_len - i);
            if (sequence == 0) {
                if (!board_prov_json_append_format(buffer, capacity, used,
                                                   "\\uFFFD")) return false;
                i++;
                continue;
            }
            if (*used + sequence >= capacity) return false;
            memcpy(buffer + *used, value + i, sequence);
            *used += sequence;
            buffer[*used] = '\0';
            i += sequence;
        }
    }
    return board_prov_json_append_format(buffer, capacity, used, "\"");
}

typedef struct {
    const uint8_t *cursor;
    const uint8_t *end;
} json_cursor_t;

static void json_skip_space(json_cursor_t *json)
{
    while (json->cursor < json->end &&
           isspace((unsigned char)*json->cursor)) {
        json->cursor++;
    }
}

static bool json_append_utf8(uint32_t codepoint, char *out, size_t capacity,
                             size_t *used)
{
    uint8_t encoded[4];
    size_t count;
    if (codepoint == 0 || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        return false;
    }
    if (codepoint <= 0x7F) {
        encoded[0] = (uint8_t)codepoint;
        count = 1;
    } else if (codepoint <= 0x7FF) {
        encoded[0] = 0xC0 | (uint8_t)(codepoint >> 6);
        encoded[1] = 0x80 | (uint8_t)(codepoint & 0x3F);
        count = 2;
    } else if (codepoint <= 0xFFFF) {
        encoded[0] = 0xE0 | (uint8_t)(codepoint >> 12);
        encoded[1] = 0x80 | (uint8_t)((codepoint >> 6) & 0x3F);
        encoded[2] = 0x80 | (uint8_t)(codepoint & 0x3F);
        count = 3;
    } else {
        encoded[0] = 0xF0 | (uint8_t)(codepoint >> 18);
        encoded[1] = 0x80 | (uint8_t)((codepoint >> 12) & 0x3F);
        encoded[2] = 0x80 | (uint8_t)((codepoint >> 6) & 0x3F);
        encoded[3] = 0x80 | (uint8_t)(codepoint & 0x3F);
        count = 4;
    }
    if (out != NULL) {
        if (*used + count >= capacity) return false;
        memcpy(out + *used, encoded, count);
    }
    *used += count;
    return true;
}

static bool json_hex4(json_cursor_t *json, uint16_t *value)
{
    if ((size_t)(json->end - json->cursor) < 4) return false;
    uint16_t result = 0;
    for (unsigned i = 0; i < 4; i++) {
        int digit = hex_value((char)json->cursor[i]);
        if (digit < 0) return false;
        result = (uint16_t)((result << 4) | (uint16_t)digit);
    }
    json->cursor += 4;
    *value = result;
    return true;
}

static bool json_decode_string(json_cursor_t *json, char *out,
                               size_t capacity, size_t *length_out)
{
    json_skip_space(json);
    if (json->cursor >= json->end || *json->cursor++ != '"') return false;
    size_t used = 0;
    while (json->cursor < json->end) {
        uint8_t value = *json->cursor++;
        if (value == '"') {
            if (out != NULL) {
                if (used >= capacity) return false;
                out[used] = '\0';
            }
            if (length_out != NULL) *length_out = used;
            return true;
        }
        if (value < 0x20) return false;
        if (value != '\\') {
            if (out != NULL) {
                if (used + 1 >= capacity) return false;
                out[used] = (char)value;
            }
            used++;
            continue;
        }
        if (json->cursor >= json->end) return false;
        value = *json->cursor++;
        char decoded;
        switch (value) {
        case '"': decoded = '"'; break;
        case '\\': decoded = '\\'; break;
        case '/': decoded = '/'; break;
        case 'b': decoded = '\b'; break;
        case 'f': decoded = '\f'; break;
        case 'n': decoded = '\n'; break;
        case 'r': decoded = '\r'; break;
        case 't': decoded = '\t'; break;
        case 'u': {
            uint16_t first;
            if (!json_hex4(json, &first)) return false;
            uint32_t codepoint = first;
            if (first >= 0xD800 && first <= 0xDBFF) {
                if ((size_t)(json->end - json->cursor) < 6 ||
                    json->cursor[0] != '\\' || json->cursor[1] != 'u') {
                    return false;
                }
                json->cursor += 2;
                uint16_t second;
                if (!json_hex4(json, &second) ||
                    second < 0xDC00 || second > 0xDFFF) {
                    return false;
                }
                codepoint = 0x10000u +
                            (((uint32_t)first - 0xD800u) << 10) +
                            ((uint32_t)second - 0xDC00u);
            } else if (first >= 0xDC00 && first <= 0xDFFF) {
                return false;
            }
            if (!json_append_utf8(codepoint, out, capacity, &used)) return false;
            continue;
        }
        default:
            return false;
        }
        if (decoded == '\0') return false;
        if (out != NULL) {
            if (used + 1 >= capacity) return false;
            out[used] = decoded;
        }
        used++;
    }
    return false;
}

static bool json_skip_value(json_cursor_t *json, unsigned depth)
{
    if (depth > 8) return false;
    json_skip_space(json);
    if (json->cursor >= json->end) return false;
    if (*json->cursor == '"') {
        return json_decode_string(json, NULL, 0, NULL);
    }
    if (*json->cursor == '{') {
        json->cursor++;
        json_skip_space(json);
        if (json->cursor < json->end && *json->cursor == '}') {
            json->cursor++;
            return true;
        }
        for (;;) {
            if (!json_decode_string(json, NULL, 0, NULL)) return false;
            json_skip_space(json);
            if (json->cursor >= json->end || *json->cursor++ != ':') return false;
            if (!json_skip_value(json, depth + 1)) return false;
            json_skip_space(json);
            if (json->cursor >= json->end) return false;
            if (*json->cursor == '}') {
                json->cursor++;
                return true;
            }
            if (*json->cursor++ != ',') return false;
        }
    }
    if (*json->cursor == '[') {
        json->cursor++;
        json_skip_space(json);
        if (json->cursor < json->end && *json->cursor == ']') {
            json->cursor++;
            return true;
        }
        for (;;) {
            if (!json_skip_value(json, depth + 1)) return false;
            json_skip_space(json);
            if (json->cursor >= json->end) return false;
            if (*json->cursor == ']') {
                json->cursor++;
                return true;
            }
            if (*json->cursor++ != ',') return false;
        }
    }

    const uint8_t *start = json->cursor;
    while (json->cursor < json->end && *json->cursor != ',' &&
           *json->cursor != '}' && *json->cursor != ']' &&
           !isspace((unsigned char)*json->cursor)) {
        json->cursor++;
    }
    return json->cursor > start;
}

bool board_prov_json_parse_credentials(const uint8_t *body, size_t body_size,
                                       char *ssid, size_t ssid_capacity,
                                       size_t *ssid_length,
                                       char *password, size_t password_capacity,
                                       size_t *password_length)
{
    json_cursor_t json = { .cursor = body, .end = body + body_size };
    bool have_ssid = false;
    bool have_password = false;
    json_skip_space(&json);
    if (json.cursor >= json.end || *json.cursor++ != '{') return false;
    json_skip_space(&json);
    if (json.cursor < json.end && *json.cursor == '}') return false;

    for (;;) {
        char key[32];
        if (!json_decode_string(&json, key, sizeof(key), NULL)) return false;
        json_skip_space(&json);
        if (json.cursor >= json.end || *json.cursor++ != ':') return false;
        if (strcmp(key, "ssid") == 0) {
            if (have_ssid || !json_decode_string(&json, ssid,
                                                  ssid_capacity,
                                                  ssid_length)) {
                return false;
            }
            have_ssid = true;
        } else if (strcmp(key, "psk") == 0 || strcmp(key, "pass") == 0 ||
                   strcmp(key, "password") == 0) {
            if (have_password || !json_decode_string(&json, password,
                                                      password_capacity,
                                                      password_length)) {
                return false;
            }
            have_password = true;
        } else if (!json_skip_value(&json, 1)) {
            return false;
        }
        json_skip_space(&json);
        if (json.cursor >= json.end) return false;
        if (*json.cursor == '}') {
            json.cursor++;
            break;
        }
        if (*json.cursor++ != ',') return false;
    }
    json_skip_space(&json);
    if (json.cursor != json.end || !have_ssid) return false;
    if (!have_password) {
        password[0] = '\0';
        *password_length = 0;
    }
    return true;
}
