/* Host unit tests for the provisioning portal's pure codec
 * (components/mosaico_board/src/board_prov_codec.c, built as is). */
#undef NDEBUG   /* Assertions must fire even under a Release (-DNDEBUG) build. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_prov_codec.h"

#define LEN(literal) (sizeof(literal) - 1)

/* Byte-counted inputs are copied to an allocation of exactly their length,
 * so a sanitizer build catches any read past it. */
static uint8_t *exact_copy(const void *bytes, size_t len)
{
    uint8_t *copy = malloc(len ? len : 1);
    assert(copy != NULL);
    if (len) memcpy(copy, bytes, len);
    return copy;
}

/* ── Credential validation ─────────────────────────────────────────────── */

static bool ssid_ok(const char *bytes, size_t len)
{
    uint8_t *copy = exact_copy(bytes, len);
    const bool valid = board_prov_ssid_is_valid((const char *)copy, len);
    free(copy);
    return valid;
}

static bool password_ok(const char *bytes, size_t len)
{
    uint8_t *copy = exact_copy(bytes, len);
    const bool valid = board_prov_password_is_valid((const char *)copy, len);
    free(copy);
    return valid;
}

static void test_ssid_lengths_and_whitespace(void)
{
    char ssid[PROV_SSID_MAX + 1];
    memset(ssid, 'a', sizeof(ssid));

    assert(ssid_ok("Home", 4));
    assert(!ssid_ok("", 0));
    assert(ssid_ok(ssid, 1));
    assert(ssid_ok(ssid, PROV_SSID_MAX));
    assert(!ssid_ok(ssid, PROV_SSID_MAX + 1));

    /* All-ASCII-whitespace names are refused; one visible byte is enough. */
    assert(!ssid_ok(" ", 1));
    assert(!ssid_ok(" \t\n\v\f\r", 6));
    assert(ssid_ok(" a ", 3));
    /* A non-ASCII space (U+00A0, U+3000) counts as a visible byte. */
    assert(ssid_ok("\xC2\xA0", 2));
    assert(ssid_ok("\xE3\x80\x80", 3));
    /* The validator counts bytes: an embedded NUL is a one-byte sequence.
     * The decoders refuse NUL before any SSID reaches it (see below). */
    assert(ssid_ok("a\0b", 3));
    assert(ssid_ok("\0", 1));
}

static void test_ssid_utf8(void)
{
    assert(ssid_ok("\xE5\x92\x96\xE5\x95\xA1", 6));            /* 咖啡 */
    assert(ssid_ok("caf\xC3\xA9", 5));                         /* café */
    assert(ssid_ok("\xF0\x9F\x93\xB6", 4));                    /* U+1F4F6 */
    assert(ssid_ok("\xF4\x8F\xBF\xBF", 4));                    /* U+10FFFF */
    assert(ssid_ok("\xED\x9F\xBF", 3));                        /* U+D7FF */
    assert(ssid_ok("\xEE\x80\x80", 3));                        /* U+E000 */
    assert(ssid_ok("\xE0\xA0\x80", 3));                        /* U+0800 */
    assert(ssid_ok("\xF0\x90\x80\x80", 4));                    /* U+10000 */
    assert(ssid_ok("\xC2\x80", 2));                            /* U+0080 */

    /* Truncated sequences, at the end and before an ASCII byte. */
    assert(!ssid_ok("\xE5\x92", 2));
    assert(!ssid_ok("a\xC3", 2));
    assert(!ssid_ok("\xF0\x9F\x93", 3));
    assert(!ssid_ok("\xC3" "a", 2));
    assert(!ssid_ok("\xE5\x92" "a", 3));
    /* Overlong encodings of '/' and of U+07FF / U+FFFF. */
    assert(!ssid_ok("\xC0\xAF", 2));
    assert(!ssid_ok("\xC1\xBF", 2));
    assert(!ssid_ok("\xE0\x80\xAF", 3));
    assert(!ssid_ok("\xE0\x9F\xBF", 3));
    assert(!ssid_ok("\xF0\x80\x80\xAF", 4));
    assert(!ssid_ok("\xF0\x8F\xBF\xBF", 4));
    /* UTF-16 surrogates and code points past U+10FFFF. */
    assert(!ssid_ok("\xED\xA0\x80", 3));
    assert(!ssid_ok("\xED\xBF\xBF", 3));
    assert(!ssid_ok("\xF4\x90\x80\x80", 4));
    assert(!ssid_ok("\xF5\x80\x80\x80", 4));
    assert(!ssid_ok("\xFF", 1));
    /* A stray continuation byte and a lead byte without continuations. */
    assert(!ssid_ok("\x80", 1));
    assert(!ssid_ok("ab\xBF", 3));
    assert(!ssid_ok("\xE5" "ab", 3));
    /* A bad byte anywhere invalidates an otherwise visible name. */
    assert(!ssid_ok("Home\xC3", 5));
}

static void test_password_rules(void)
{
    char key[PROV_PASSWORD_MAX + 1];
    memset(key, 'x', sizeof(key));

    assert(password_ok("", 0));                /* an open network */
    assert(!password_ok(key, 1));
    assert(!password_ok(key, 7));
    assert(password_ok(key, 8));
    assert(password_ok(key, PROV_PASSWORD_MAX - 1));
    assert(!password_ok(key, PROV_PASSWORD_MAX + 1));

    /* 64 bytes is the raw PSK form: hexadecimal digits only, either case. */
    assert(!password_ok(key, PROV_PASSWORD_MAX));
    memset(key, 'a', PROV_PASSWORD_MAX);
    assert(password_ok(key, PROV_PASSWORD_MAX));
    memset(key, 'F', PROV_PASSWORD_MAX);
    key[10] = '0';
    key[63] = '9';
    assert(password_ok(key, PROV_PASSWORD_MAX));
    key[20] = 'g';
    assert(!password_ok(key, PROV_PASSWORD_MAX));
    key[20] = ' ';
    assert(!password_ok(key, PROV_PASSWORD_MAX));
    key[20] = '\0';
    assert(!password_ok(key, PROV_PASSWORD_MAX));

    /* Passphrases below 64 bytes may be UTF-8, which must be valid. */
    assert(password_ok("p\xC3\xA4ssword", 9));
    assert(password_ok("\xE5\xAF\x86\xE7\xA0\x81\xE5\xAF\x86\xE7\xA0\x81", 12));
    assert(!password_ok("password\xC3", 9));             /* truncated */
    assert(!password_ok("password\xC0\xAF", 10));        /* overlong */
    assert(!password_ok("password\xED\xA0\x80", 11));    /* surrogate */
    assert(!password_ok("\x80password", 9));             /* stray */
    /* Bytes are counted, so a NUL inside a passphrase is not refused here;
     * both decoders refuse it first. */
    assert(password_ok("pass\0word", 9));
    /* Length is checked before content: 7 valid bytes stay too short. */
    assert(!password_ok("\xE5\xAF\x86\xE7\xA0\x81" "a", 7));
}

/* ── Form decoding ─────────────────────────────────────────────────────── */

static form_value_result_t form(const char *body, const char *key,
                                char *out, size_t out_size, size_t *len)
{
    memset(out, '#', out_size);
    return board_prov_form_get_value(body, key, out, out_size, len);
}

static void test_form_values(void)
{
    char out[PROV_SSID_MAX + 1];
    size_t len = 99;

    assert(form("ssid=Home&password=secret123", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_OK);
    assert(len == 4 && strcmp(out, "Home") == 0);
    assert(form("ssid=Home&password=secret123", "password", out, sizeof(out),
                &len) == FORM_VALUE_OK);
    assert(len == 9 && strcmp(out, "secret123") == 0);

    /* '+' is a space, %XX is a byte in either case, UTF-8 passes through. */
    assert(form("ssid=My+Home%21", "ssid", out, sizeof(out), &len) == FORM_VALUE_OK);
    assert(len == 8 && strcmp(out, "My Home!") == 0);
    assert(form("ssid=%6a%6A%2b", "ssid", out, sizeof(out), &len) == FORM_VALUE_OK);
    assert(len == 3 && strcmp(out, "jj+") == 0);
    assert(form("ssid=%E5%92%96%E5%95%A1", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_OK);
    assert(len == 6 && memcmp(out, "\xE5\x92\x96\xE5\x95\xA1", 7) == 0);
    /* Only the first '=' separates; later ones belong to the value. */
    assert(form("password=a=b", "password", out, sizeof(out), &len) ==
           FORM_VALUE_OK);
    assert(len == 3 && strcmp(out, "a=b") == 0);
    /* An empty value is a value; the length pointer is optional. */
    assert(form("ssid=&password=x", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_OK);
    assert(len == 0 && out[0] == '\0');
    assert(form("a=1&ssid=Home&b=2", "ssid", out, sizeof(out), NULL) ==
           FORM_VALUE_OK);
    assert(strcmp(out, "Home") == 0);
    /* Empty pairs and other keys' malformed values are not this key's
     * business. */
    assert(form("&&ssid=Home&", "ssid", out, sizeof(out), &len) == FORM_VALUE_OK);
    assert(len == 4 && strcmp(out, "Home") == 0);
    assert(form("password=%zz&ssid=ok", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_OK);
    assert(len == 2 && strcmp(out, "ok") == 0);
}

static void test_form_missing_and_duplicate(void)
{
    char out[PROV_SSID_MAX + 1];
    size_t len = 0;

    assert(form("", "ssid", out, sizeof(out), &len) == FORM_VALUE_MISSING);
    assert(form("password=x", "ssid", out, sizeof(out), &len) == FORM_VALUE_MISSING);
    /* Keys match exactly: neither a prefix nor a suffix, and not without '='. */
    assert(form("ssidx=1", "ssid", out, sizeof(out), &len) == FORM_VALUE_MISSING);
    assert(form("xssid=1", "ssid", out, sizeof(out), &len) == FORM_VALUE_MISSING);
    assert(form("ssid&password=x", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_MISSING);
    assert(form("SSID=Home", "ssid", out, sizeof(out), &len) == FORM_VALUE_MISSING);
    /* An encoded key is not decoded before it is compared. */
    assert(form("ss%69d=Home", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_MISSING);

    assert(form("ssid=a&ssid=b", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_DUPLICATE);
    assert(form("ssid=a&x=1&ssid=a", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_DUPLICATE);
    /* The duplicate wins over a malformed second value... */
    assert(form("ssid=ok&ssid=%G1", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_DUPLICATE);
    /* ...and a malformed first value is reported before the duplicate. */
    assert(form("ssid=%G1&ssid=ok", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_INVALID);
}

static void test_form_malformed_escapes_and_nul(void)
{
    char out[PROV_SSID_MAX + 1];
    size_t len = 0;

    /* Bad percent escapes: truncated at the end of the body or of the pair,
     * and non-hex digits in either position. */
    assert(form("ssid=%", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=%4", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=ab%", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=%4&password=x", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_INVALID);
    assert(form("ssid=%&password=x", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_INVALID);
    assert(form("ssid=%G1", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=%4G", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=%%41", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=% 1", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    /* NUL cannot live in esp_wifi's credential fields. */
    assert(form("ssid=%00", "ssid", out, sizeof(out), &len) == FORM_VALUE_INVALID);
    assert(form("ssid=ab%00cd", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_INVALID);
    /* A body is a C string: an embedded NUL ends it, hiding what follows. */
    assert(form("x=1\0ssid=Home", "ssid", out, sizeof(out), &len) ==
           FORM_VALUE_MISSING);
}

static void test_form_lengths(void)
{
    char body[8 + 3 * (PROV_SSID_MAX + 1) + 1];
    char out[PROV_SSID_MAX + 1];
    size_t len = 0;

    /* 32 decoded bytes fill a 33-byte buffer; 33 do not, however encoded. */
    memcpy(body, "ssid=", 5);
    memset(body + 5, 'a', PROV_SSID_MAX);
    body[5 + PROV_SSID_MAX] = '\0';
    assert(form(body, "ssid", out, sizeof(out), &len) == FORM_VALUE_OK);
    assert(len == PROV_SSID_MAX && strlen(out) == PROV_SSID_MAX);
    body[5 + PROV_SSID_MAX] = 'a';
    body[6 + PROV_SSID_MAX] = '\0';
    assert(form(body, "ssid", out, sizeof(out), &len) == FORM_VALUE_TOO_LONG);

    char *cursor = body + 5;
    for (size_t i = 0; i < PROV_SSID_MAX; i++, cursor += 3) memcpy(cursor, "%41", 3);
    *cursor = '\0';
    assert(form(body, "ssid", out, sizeof(out), &len) == FORM_VALUE_OK);
    assert(len == PROV_SSID_MAX && out[0] == 'A' && out[PROV_SSID_MAX] == '\0');
    memcpy(cursor, "+", 2);
    assert(form(body, "ssid", out, sizeof(out), &len) == FORM_VALUE_TOO_LONG);

    /* The smallest buffer holds only the terminator. */
    char one[1];
    assert(board_prov_form_get_value("ssid=", "ssid", one, 1, &len) == FORM_VALUE_OK);
    assert(len == 0 && one[0] == '\0');
    assert(board_prov_form_get_value("ssid=a", "ssid", one, 1, &len) ==
           FORM_VALUE_TOO_LONG);
    /* Length is reported before a malformed escape later in the value. */
    assert(board_prov_form_get_value("ssid=ab%zz", "ssid", one, 1, &len) ==
           FORM_VALUE_TOO_LONG);
}

/* ── JSON output ───────────────────────────────────────────────────────── */

static void test_json_append_format(void)
{
    char buffer[16];
    size_t used = 0;

    assert(board_prov_json_append_format(buffer, sizeof(buffer), &used,
                                         "{\"n\":%d", 42));
    assert(used == 7 && strcmp(buffer, "{\"n\":42") == 0);
    assert(board_prov_json_append_format(buffer, sizeof(buffer), &used, "%s", "}"));
    assert(used == 8 && strcmp(buffer, "{\"n\":42}") == 0);

    /* Exactly full: the output and its terminator fit, nothing more does. */
    assert(board_prov_json_append_format(buffer, sizeof(buffer), &used,
                                         "%s", "1234567"));
    assert(used == 15 && buffer[15] == '\0');
    assert(!board_prov_json_append_format(buffer, sizeof(buffer), &used, "x"));
    assert(used == 15);
    assert(board_prov_json_append_format(buffer, sizeof(buffer), &used, "%s", ""));
    assert(used == 15);

    /* One byte short fails and leaves the count alone. */
    used = 10;
    assert(!board_prov_json_append_format(buffer, sizeof(buffer), &used,
                                          "%s", "abcdef"));
    assert(used == 10);
    assert(board_prov_json_append_format(buffer, sizeof(buffer), &used,
                                         "%s", "abcde"));
    assert(used == 15 && strcmp(buffer + 10, "abcde") == 0);

    /* A cursor at or past the end is refused before anything is written. */
    used = sizeof(buffer);
    assert(!board_prov_json_append_format(buffer, sizeof(buffer), &used, "%s", ""));
    used = sizeof(buffer) + 5;
    assert(!board_prov_json_append_format(buffer, sizeof(buffer), &used, "%s", ""));
    assert(used == sizeof(buffer) + 5);
}

static const char *json_string(const void *value, size_t len, char *buffer,
                               size_t capacity, size_t *used)
{
    uint8_t *copy = exact_copy(value, len);
    *used = 0;
    const bool appended = board_prov_json_append_string(buffer, capacity, used,
                                                        copy, len);
    free(copy);
    if (!appended) return NULL;
    assert(strlen(buffer) == *used);
    return buffer;
}

static void test_json_append_string_escapes(void)
{
    char buffer[256];
    size_t used = 0;
    const char *out;

    out = json_string("Home", 4, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"Home\"") == 0 && used == 6);
    out = json_string("", 0, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\"") == 0);

    out = json_string("a\"b\\c/", 6, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"a\\\"b\\\\c/\"") == 0);
    out = json_string("\b\f\n\r\t", 5, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\b\\f\\n\\r\\t\"") == 0);
    /* Other controls, NUL included, as \u00XX; DEL is printable JSON. */
    out = json_string("\x01\x1f\x0b\0\x7f", 5, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\u0001\\u001f\\u000b\\u0000\x7f\"") == 0);
    out = json_string(" ~", 2, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\" ~\"") == 0);
}

static void test_json_append_string_utf8(void)
{
    char buffer[256];
    size_t used = 0;
    const char *out;

    /* Valid UTF-8 is copied byte for byte. */
    out = json_string("caf\xC3\xA9 \xE5\x92\x96 \xF0\x9F\x93\xB6", 14,
                      buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"caf\xC3\xA9 \xE5\x92\x96 \xF0\x9F\x93\xB6\"") == 0);

    /* Every byte of an invalid sequence becomes U+FFFD, and decoding resumes
     * at the next byte: truncated, overlong, surrogate, out of range. */
    out = json_string("a\xC3", 2, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"a\\uFFFD\"") == 0);
    out = json_string("\xE5\x92", 2, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\\uFFFD\"") == 0);
    out = json_string("\xC3" "a", 2, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFDa\"") == 0);
    out = json_string("\xC0\xAF", 2, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\\uFFFD\"") == 0);
    out = json_string("\xE0\x80\xAF", 3, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\\uFFFD\\uFFFD\"") == 0);
    out = json_string("\xED\xA0\x80", 3, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\\uFFFD\\uFFFD\"") == 0);
    out = json_string("\xF4\x90\x80\x80", 4, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\\uFFFD\\uFFFD\\uFFFD\"") == 0);
    out = json_string("\x80\xFF", 2, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\\uFFFD\"") == 0);
    /* A lead byte followed by a valid sequence keeps that sequence. */
    out = json_string("\xE5\xC3\xA9", 3, buffer, sizeof(buffer), &used);
    assert(out && strcmp(out, "\"\\uFFFD\xC3\xA9\"") == 0);
}

static void test_json_append_string_bounds(void)
{
    char buffer[64];
    size_t used = 0;

    /* "abc" needs 5 bytes plus a terminator. */
    assert(json_string("abc", 3, buffer, 6, &used) != NULL);
    assert(json_string("abc", 3, buffer, 5, &used) == NULL);
    /* A multibyte sequence must fit whole, with room for the terminator. */
    assert(json_string("\xE5\x92\x96", 3, buffer, 6, &used) != NULL);
    assert(strcmp(buffer, "\"\xE5\x92\x96\"") == 0);
    used = 0;
    assert(!board_prov_json_append_string(buffer, 4, &used,
                                          (const uint8_t *)"\xE5\x92\x96", 3));
    assert(used == 1);          /* the opening quote had been appended */
    /* An escape needs its whole six bytes. */
    assert(json_string("\x01", 1, buffer, 9, &used) != NULL);
    assert(json_string("\x01", 1, buffer, 8, &used) == NULL);
    assert(json_string("\xFF", 1, buffer, 9, &used) != NULL);
    assert(json_string("\xFF", 1, buffer, 8, &used) == NULL);

    /* The worst SSID: 32 control bytes, each six bytes long when escaped. */
    char controls[PROV_SSID_MAX];
    memset(controls, 0x01, sizeof(controls));
    char large[6 * PROV_SSID_MAX + 3];
    assert(json_string(controls, sizeof(controls), large, sizeof(large), &used));
    assert(used == 6 * PROV_SSID_MAX + 2);
    assert(json_string(controls, sizeof(controls), large, sizeof(large) - 1,
                       &used) == NULL);
}

/* ── Credential JSON ───────────────────────────────────────────────────── */

typedef struct {
    bool ok;
    char ssid[PROV_SSID_MAX + 1];
    char password[PROV_PASSWORD_MAX + 1];
    size_t ssid_len;
    size_t password_len;
} credentials_t;

static credentials_t parse_bytes(const char *body, size_t size)
{
    credentials_t result;
    memset(&result, '#', sizeof(result));
    uint8_t *copy = exact_copy(body, size);
    result.ok = board_prov_json_parse_credentials(
            copy, size,
            result.ssid, sizeof(result.ssid), &result.ssid_len,
            result.password, sizeof(result.password), &result.password_len);
    free(copy);
    return result;
}

static credentials_t parse(const char *body)
{
    return parse_bytes(body, strlen(body));
}

static void test_json_credentials(void)
{
    credentials_t c = parse("{\"ssid\":\"Home\",\"password\":\"secret123\"}");
    assert(c.ok && strcmp(c.ssid, "Home") == 0 && c.ssid_len == 4);
    assert(strcmp(c.password, "secret123") == 0 && c.password_len == 9);

    /* Password aliases, member order and whitespace. */
    c = parse(" \t\r\n{ \"psk\" : \"secret123\" , \"ssid\" : \"Home\" } \n");
    assert(c.ok && strcmp(c.ssid, "Home") == 0 && strcmp(c.password, "secret123") == 0);
    c = parse("{\"ssid\":\"Home\",\"pass\":\"secret123\"}");
    assert(c.ok && strcmp(c.password, "secret123") == 0);
    /* No password is an open network. */
    c = parse("{\"ssid\":\"Open Cafe\"}");
    assert(c.ok && strcmp(c.ssid, "Open Cafe") == 0);
    assert(c.password_len == 0 && c.password[0] == '\0');
    c = parse("{\"ssid\":\"Home\",\"password\":\"\"}");
    assert(c.ok && c.password_len == 0 && c.password[0] == '\0');

    /* Other members of any shape are skipped. */
    c = parse("{\"v\":2,\"ssid\":\"Home\",\"hidden\":false,\"n\":null,"
              "\"rssi\":-61.5e0,\"tags\":[\"a\",{\"b\":[1,2,{}]},[]],"
              "\"meta\":{\"k\":\"v\\\"}\",\"e\":{}},\"password\":\"secret123\"}");
    assert(c.ok && strcmp(c.ssid, "Home") == 0 && strcmp(c.password, "secret123") == 0);
    /* Keys match exactly, so near misses are skipped as unknown members. */
    c = parse("{\"SSID\":\"x\",\"ssid \":\"y\",\"ssid\":\"Home\"}");
    assert(c.ok && strcmp(c.ssid, "Home") == 0);
    /* Unknown members may repeat. */
    c = parse("{\"x\":1,\"x\":2,\"ssid\":\"Home\"}");
    assert(c.ok);
}

static void test_json_string_escapes(void)
{
    credentials_t c = parse("{\"ssid\":\"a\\\"b\\\\c\\/d\\b\\f\\n\\r\\t\"}");
    assert(c.ok && strcmp(c.ssid, "a\"b\\c/d\b\f\n\r\t") == 0 && c.ssid_len == 12);

    /* \u escapes become UTF-8 of one to four bytes, surrogate pairs joined. */
    c = parse("{\"ssid\":\"\\u0041\\u00e9\\u4E2D\\ud83d\\uDE00\"}");
    assert(c.ok && c.ssid_len == 1 + 2 + 3 + 4);
    assert(memcmp(c.ssid, "A\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80", 11) == 0);
    c = parse("{\"ssid\":\"\\u007f\\u0080\\u07ff\\u0800\\uffff\"}");
    assert(c.ok && memcmp(c.ssid, "\x7f\xC2\x80\xDF\xBF\xE0\xA0\x80\xEF\xBF\xBF", 12) == 0);
    c = parse("{\"ssid\":\"\\udbff\\udfff\"}");
    assert(c.ok && memcmp(c.ssid, "\xF4\x8F\xBF\xBF", 5) == 0);

    /* Raw bytes are copied unchecked; the SSID validator catches bad UTF-8. */
    c = parse("{\"ssid\":\"caf\xC3\xA9\",\"password\":\"\xFF\xFEsecret\"}");
    assert(c.ok && strcmp(c.ssid, "caf\xC3\xA9") == 0 && c.password_len == 8);
    assert(!board_prov_password_is_valid(c.password, c.password_len));
}

static void test_json_malformed_strings(void)
{
    /* Embedded NUL, escaped or raw, and raw control characters. */
    assert(!parse("{\"ssid\":\"a\\u0000b\"}").ok);
    assert(!parse_bytes("{\"ssid\":\"a\0b\"}", LEN("{\"ssid\":\"a\0b\"}")).ok);
    assert(!parse("{\"ssid\":\"a\x01" "b\"}").ok);
    assert(!parse("{\"ssid\":\"a\tb\"}").ok);
    assert(!parse("{\"ssid\":\"a\nb\"}").ok);
    /* Surrogates must pair: high then low, nothing else. */
    assert(!parse("{\"ssid\":\"\\ud83d\"}").ok);
    assert(!parse("{\"ssid\":\"\\ud83dx\"}").ok);
    assert(!parse("{\"ssid\":\"\\ud83d\\u0041\"}").ok);
    assert(!parse("{\"ssid\":\"\\ud83d\\ud83d\"}").ok);
    assert(!parse("{\"ssid\":\"\\ude00\"}").ok);
    assert(!parse("{\"ssid\":\"\\ude00\\ud83d\"}").ok);
    /* Bad and truncated escapes. */
    assert(!parse("{\"ssid\":\"\\u00zz\"}").ok);
    assert(!parse("{\"ssid\":\"\\u12\"}").ok);
    assert(!parse("{\"ssid\":\"\\u").ok);
    assert(!parse("{\"ssid\":\"\\x41\"}").ok);
    assert(!parse("{\"ssid\":\"\\'\"}").ok);
    assert(!parse("{\"ssid\":\"\\").ok);
    /* Unterminated strings, in a value and in a key. */
    assert(!parse("{\"ssid\":\"Home}").ok);
    assert(!parse("{\"ssid\":\"Home").ok);
    assert(!parse("{\"ssid").ok);
    /* A bad string is refused inside a skipped member too. */
    assert(!parse("{\"x\":\"\\ud83d\",\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":[\"\x01\"],\"ssid\":\"Home\"}").ok);
}

static void test_json_malformed_structure(void)
{
    assert(!parse("").ok);
    assert(!parse("   ").ok);
    assert(!parse("{}").ok);                         /* no SSID */
    assert(!parse("{ }").ok);
    assert(!parse("{\"password\":\"secret123\"}").ok);
    assert(!parse("[\"ssid\",\"Home\"]").ok);
    assert(!parse("\"ssid\"").ok);
    assert(!parse("{\"ssid\":\"Home\"").ok);          /* unclosed object */
    assert(!parse("{\"ssid\" \"Home\"}").ok);         /* missing ':' */
    assert(!parse("{\"ssid\":\"Home\" \"password\":\"x\"}").ok);  /* missing ',' */
    assert(!parse("{\"ssid\":\"Home\",}").ok);        /* trailing comma */
    assert(!parse("{,\"ssid\":\"Home\"}").ok);
    assert(!parse("{ssid:\"Home\"}").ok);             /* unquoted key */
    assert(!parse("{\"ssid\":Home}").ok);             /* unquoted value */
    assert(!parse("{\"ssid\":42}").ok);
    assert(!parse("{\"ssid\":null}").ok);
    assert(!parse("{\"ssid\":\"Home\",\"password\":123}").ok);
    assert(!parse("{\"x\":,\"ssid\":\"Home\"}").ok);  /* empty value */
    assert(!parse("{\"x\":[1,],\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":[1 2],\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":{\"a\"},\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":{1:2},\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":[1,\"ssid\":\"Home\"}").ok);
    /* Nothing may follow the object but whitespace, NUL included. */
    assert(!parse("{\"ssid\":\"Home\"}x").ok);
    assert(!parse("{\"ssid\":\"Home\"}{}").ok);
    assert(!parse_bytes("{\"ssid\":\"Home\"}\0", LEN("{\"ssid\":\"Home\"}\0")).ok);
    /* The body is exactly body_size bytes: a cut object is incomplete. */
    const char *whole = "{\"ssid\":\"Home\"}";
    assert(parse_bytes(whole, strlen(whole)).ok);
    for (size_t cut = 0; cut < strlen(whole); cut++) {
        assert(!parse_bytes(whole, cut).ok);
    }
    /* Duplicates of the members the portal consumes. */
    assert(!parse("{\"ssid\":\"a\",\"ssid\":\"b\"}").ok);
    assert(!parse("{\"ssid\":\"a\",\"psk\":\"secret123\",\"password\":\"x\"}").ok);
    assert(!parse("{\"pass\":\"secret123\",\"ssid\":\"a\",\"pass\":\"y\"}").ok);
}

static void test_json_nesting_limit(void)
{
    /* A skipped member's own value is level 1; a value deeper than level 8
     * fails. Seven arrays put a scalar at level 8, eight put it at level 9. */
    assert(parse("{\"x\":[[[[[[[1]]]]]]],\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":[[[[[[[[1]]]]]]]],\"ssid\":\"Home\"}").ok);
    /* An empty container is not descended into: eight empty arrays pass,
     * nine put the innermost array at level 9. */
    assert(parse("{\"x\":[[[[[[[[]]]]]]]],\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":[[[[[[[[[]]]]]]]]],\"ssid\":\"Home\"}").ok);
    assert(parse("{\"x\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":1}}}}}}},"
                 "\"ssid\":\"Home\"}").ok);
    assert(!parse("{\"x\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":1}}}}}}}},"
                  "\"ssid\":\"Home\"}").ok);
}

static void test_json_lengths(void)
{
    char body[128 + 2 * PROV_PASSWORD_MAX];
    char text[PROV_PASSWORD_MAX + 2];

    /* A 32-byte SSID fits its 33-byte buffer; 33 bytes do not. */
    memset(text, 's', sizeof(text));
    snprintf(body, sizeof(body), "{\"ssid\":\"%.*s\"}", PROV_SSID_MAX, text);
    credentials_t c = parse(body);
    assert(c.ok && c.ssid_len == PROV_SSID_MAX && strlen(c.ssid) == PROV_SSID_MAX);
    snprintf(body, sizeof(body), "{\"ssid\":\"%.*s\"}", PROV_SSID_MAX + 1, text);
    assert(!parse(body).ok);
    /* The limit counts decoded bytes: 11 CJK characters are 33 bytes. */
    snprintf(body, sizeof(body), "{\"ssid\":\"%s\"}",
             "\\u4e2d\\u4e2d\\u4e2d\\u4e2d\\u4e2d\\u4e2d"
             "\\u4e2d\\u4e2d\\u4e2d\\u4e2d\\u4e2d");
    assert(!parse(body).ok);
    snprintf(body, sizeof(body), "{\"ssid\":\"%s\"}",
             "\\u4e2d\\u4e2d\\u4e2d\\u4e2d\\u4e2d\\u4e2d"
             "\\u4e2d\\u4e2d\\u4e2d\\u4e2d\\u00e9");
    c = parse(body);
    assert(c.ok && c.ssid_len == PROV_SSID_MAX);

    /* A 64-byte key fits its 65-byte buffer; 65 bytes do not. */
    memset(text, 'a', sizeof(text));
    snprintf(body, sizeof(body), "{\"ssid\":\"Home\",\"password\":\"%.*s\"}",
             PROV_PASSWORD_MAX, text);
    c = parse(body);
    assert(c.ok && c.password_len == PROV_PASSWORD_MAX);
    assert(board_prov_password_is_valid(c.password, c.password_len));
    snprintf(body, sizeof(body), "{\"ssid\":\"Home\",\"password\":\"%.*s\"}",
             PROV_PASSWORD_MAX + 1, text);
    assert(!parse(body).ok);

    /* Keys live in a 32-byte buffer: 31 bytes is the longest a member name,
     * known or not, may be. */
    snprintf(body, sizeof(body), "{\"%.*s\":1,\"ssid\":\"Home\"}", 31, text);
    assert(parse(body).ok);
    snprintf(body, sizeof(body), "{\"%.*s\":1,\"ssid\":\"Home\"}", 32, text);
    assert(!parse(body).ok);

    /* The buffers the caller passes bound the output, not the constants. */
    char ssid[5];
    char password[4];
    size_t ssid_len = 0;
    size_t password_len = 0;
    const char *fits = "{\"ssid\":\"Home\",\"password\":\"abc\"}";
    assert(board_prov_json_parse_credentials((const uint8_t *)fits, strlen(fits),
                                             ssid, sizeof(ssid), &ssid_len,
                                             password, sizeof(password),
                                             &password_len));
    assert(ssid_len == 4 && password_len == 3 && strcmp(password, "abc") == 0);
    const char *too_long = "{\"ssid\":\"Homes\",\"password\":\"abc\"}";
    assert(!board_prov_json_parse_credentials((const uint8_t *)too_long,
                                              strlen(too_long),
                                              ssid, sizeof(ssid), &ssid_len,
                                              password, sizeof(password),
                                              &password_len));
}

int main(void)
{
    test_ssid_lengths_and_whitespace();
    test_ssid_utf8();
    test_password_rules();
    test_form_values();
    test_form_missing_and_duplicate();
    test_form_malformed_escapes_and_nul();
    test_form_lengths();
    test_json_append_format();
    test_json_append_string_escapes();
    test_json_append_string_utf8();
    test_json_append_string_bounds();
    test_json_credentials();
    test_json_string_escapes();
    test_json_malformed_strings();
    test_json_malformed_structure();
    test_json_nesting_limit();
    test_json_lengths();
    puts("provisioning codec: all tests passed");
    return 0;
}
