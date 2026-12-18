/**
 * The provisioning portal's pure codec (board_prov_codec.c, host-testable).
 *
 * Form (URL) decoding, JSON string escaping and the credential JSON parser,
 * with the UTF-8 and Wi-Fi credential checks they share. Nothing here calls
 * ESP-IDF, lwIP or the RTOS; sim/test_prov_codec.c exercises every function.
 * Lengths are byte counts: an SSID or password may hold UTF-8 and is not
 * NUL-terminated inside esp_wifi's credential structures.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* esp_wifi's credential fields: a 32-byte SSID and a 64-byte WPA key. */
#define PROV_SSID_MAX       32
#define PROV_PASSWORD_MAX   64

typedef enum {
    FORM_VALUE_OK,
    FORM_VALUE_MISSING,
    FORM_VALUE_DUPLICATE,
    FORM_VALUE_INVALID,
    FORM_VALUE_TOO_LONG,
} form_value_result_t;

/* 1..PROV_SSID_MAX bytes of valid UTF-8 that are not all ASCII whitespace. */
bool board_prov_ssid_is_valid(const char *ssid, size_t len);

/* Empty (an open network), 8..63 bytes of valid UTF-8 (a passphrase), or
 * exactly PROV_PASSWORD_MAX hexadecimal digits (a raw PSK). */
bool board_prov_password_is_valid(const char *password, size_t len);

/* Decode the value of `key` in a NUL-terminated
 * application/x-www-form-urlencoded body into `out` (NUL-terminated, at most
 * out_size - 1 bytes; `out_len` may be NULL). '+' decodes to a space and %XX
 * to its byte. MISSING when the key is absent, DUPLICATE when it appears
 * twice, INVALID for a malformed escape or a decoded NUL, TOO_LONG when the
 * value does not fit. */
form_value_result_t board_prov_form_get_value(const char *body, const char *key,
                                              char *out, size_t out_size,
                                              size_t *out_len);

/* Append printf output at buffer[*used], keeping it NUL-terminated within
 * `capacity`. False, with *used unchanged, when it does not fit. */
bool board_prov_json_append_format(char *buffer, size_t capacity, size_t *used,
                                   const char *format, ...);

/* Append `value_len` bytes as a quoted JSON string: '"' and '\\' and the
 * control characters escaped, valid UTF-8 copied, and each byte of an invalid
 * sequence replaced by �. False when it does not fit. */
bool board_prov_json_append_string(char *buffer, size_t capacity, size_t *used,
                                   const uint8_t *value, size_t value_len);

/* Parse the credential object {"ssid": ..., "psk"|"pass"|"password": ...}
 * spanning exactly `body_size` bytes. The SSID is required and the password
 * optional (empty when absent); other members are skipped unless a value in
 * them sits more than 8 levels deep (the member's own value is level 1).
 * Each string is decoded, escapes included, into a NUL-terminated buffer of
 * the given capacity; its bytes are not checked for UTF-8 here, the two
 * validators above do that. A second SSID or password, an oversized string
 * or key, a \u0000 or raw control character, a lone surrogate or any text
 * after the object fails. */
bool board_prov_json_parse_credentials(const uint8_t *body, size_t body_size,
                                       char *ssid, size_t ssid_capacity,
                                       size_t *ssid_length,
                                       char *password, size_t password_capacity,
                                       size_t *password_length);

#ifdef __cplusplus
}
#endif
