/* SPDX-License-Identifier: Apache-2.0 */
/**
 * Minimal, allocation-free, portable JSON string escaping and flat key/value
 * lookup helpers shared across firmware and host ASan/UBSan tests (no cJSON
 * dependency required).
 */
#pragma once

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool mosaico_json_is_escaped_quote(const char *start, const char *p)
{
    size_t backslashes = 0u;
    while (p > start && p[-1] == '\\') {
        ++backslashes;
        --p;
    }
    return (backslashes & 1u) != 0u;
}

/**
 * Escape `src` for embedding inside a JSON string literal (without outer quotes).
 * Always NUL-terminates `dst` when `cap > 0`. Returns bytes written (excluding NUL).
 */
static inline size_t mosaico_json_escape(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) return 0u;
    size_t o = 0u;
    if (!src) {
        dst[0] = '\0';
        return 0u;
    }
    for (const unsigned char *p = (const unsigned char *)src; *p && o + 1u < cap; ++p) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (o + 2u >= cap) break;
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c == '\n' || c == '\r' || c == '\t') {
            if (o + 2u >= cap) break;
            dst[o++] = '\\';
            dst[o++] = (c == '\n') ? 'n' : (c == '\r' ? 'r' : 't');
        } else if (c < 0x20u) {
            continue;
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
    return o;
}

/**
 * Locate the start of the JSON value associated with `"key":` inside `json`.
 * Skips escaped quotes properly (including trailing `\\"` before closing quote).
 * Returns NULL when not found.
 */
static inline const char *mosaico_json_find_val(const char *json, const char *key)
{
    if (!json || !key || !key[0]) return NULL;
    const size_t klen = strlen(key);
    const char *p = json;
    bool in_str = false;
    while (*p) {
        if (*p == '"' && !mosaico_json_is_escaped_quote(json, p)) {
            if (!in_str) {
                if (strncmp(p + 1, key, klen) == 0 && p[1 + klen] == '"' &&
                    !mosaico_json_is_escaped_quote(p + 1, p + 1 + klen)) {
                    const char *q = p + 2 + klen;
                    while (*q && isspace((unsigned char)*q)) ++q;
                    if (*q == ':') {
                        ++q;
                        while (*q && isspace((unsigned char)*q)) ++q;
                        return q;
                    }
                }
            }
            in_str = !in_str;
        }
        ++p;
    }
    return NULL;
}

/**
 * Extract and unescape a JSON string value for `key` into `dst` (NUL-terminated).
 * Truncates cleanly to `cap - 1` bytes when the string exceeds `cap`.
 */
static inline bool mosaico_json_get_str(const char *json, const char *key,
                                        char *dst, size_t cap)
{
    if (!dst || cap == 0u) return false;
    const char *v = mosaico_json_find_val(json, key);
    if (!v || *v != '"') return false;
    ++v;
    size_t o = 0u;
    while (*v && *v != '"') {
        char ch = *v++;
        if (ch == '\\' && *v) {
            char e = *v++;
            if (e == 'n') ch = '\n';
            else if (e == 'r') ch = '\r';
            else if (e == 't') ch = '\t';
            else ch = e;
        }
        if (o + 1u < cap) dst[o++] = ch;
    }
    if (*v != '"') return false;
    dst[o] = '\0';
    return true;
}

/**
 * Extract an integer (or boolean coerced to 1/0) value for `key`.
 */
static inline bool mosaico_json_get_int(const char *json, const char *key, int32_t *out)
{
    if (!out) return false;
    const char *v = mosaico_json_find_val(json, key);
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0 && !isalnum((unsigned char)v[4])) {
        *out = 1;
        return true;
    }
    if (strncmp(v, "false", 5) == 0 && !isalnum((unsigned char)v[5])) {
        *out = 0;
        return true;
    }
    if (*v != '-' && !isdigit((unsigned char)*v)) return false;
    char *end = NULL;
    long val = strtol(v, &end, 10);
    if (end == v) return false;
    *out = (int32_t)val;
    return true;
}

/**
 * Extract a boolean value (`true`/`false` or integer non-zero/zero) for `key`.
 */
static inline bool mosaico_json_get_bool(const char *json, const char *key, bool *out)
{
    if (!out) return false;
    int32_t v = 0;
    if (!mosaico_json_get_int(json, key, &v)) return false;
    *out = (v != 0);
    return true;
}

#ifdef __cplusplus
}
#endif
