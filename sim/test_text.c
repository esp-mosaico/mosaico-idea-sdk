#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "mosaico_text.h"

static bool supports_ascii_and_zhong(uint32_t codepoint, const void *context)
{
    (void)context;
    return codepoint <= 0x7fu || codepoint == 0x4e2du;
}

int main(void)
{
    char text[8] = {0};
    size_t used = 0;

    mosaico_text_append(text, sizeof(text), &used, "%s", "abc");
    assert(used == 3);
    assert(strcmp(text, "abc") == 0);

    mosaico_text_append(text, sizeof(text), &used, "-%s", "123456789");
    assert(used == sizeof(text) - 1u);
    assert(strcmp(text, "abc-123") == 0);

    mosaico_text_append(text, sizeof(text), &used, "ignored");
    assert(used == sizeof(text) - 1u);
    assert(strcmp(text, "abc-123") == 0);

    char display[32];
    size_t display_size = mosaico_text_copy_supported_utf8(
        display, sizeof(display), "A中🙂B", supports_ascii_and_zhong, NULL);
    assert(display_size == strlen("A中·B"));
    assert(strcmp(display, "A中·B") == 0);

    display_size = mosaico_text_copy_supported_utf8(
        display, sizeof(display), "line\nnext", supports_ascii_and_zhong, NULL);
    assert(display_size == strlen("line next"));
    assert(strcmp(display, "line next") == 0);

    display_size = mosaico_text_copy_supported_utf8(
        display, sizeof(display), "\xf0\x28\x8c\x28", supports_ascii_and_zhong,
        NULL);
    assert(display_size == strlen("?(?("));
    assert(strcmp(display, "?(?(") == 0);

    char exact[4];
    display_size = mosaico_text_copy_supported_utf8(
        exact, sizeof(exact), "中B", supports_ascii_and_zhong, NULL);
    assert(display_size == strlen("中"));
    assert(strcmp(exact, "中") == 0);

    char exact_voice_source[88];
    char voice_line[88];
    memset(exact_voice_source, 'x', sizeof(exact_voice_source) - 1u);
    exact_voice_source[sizeof(exact_voice_source) - 1u] = '\0';
    display_size = mosaico_text_copy_line_ellipsis(
        voice_line, sizeof(voice_line), exact_voice_source);
    assert(display_size == sizeof(voice_line) - 1u);
    assert(memcmp(voice_line, exact_voice_source, sizeof(voice_line)) == 0);

    char long_ascii_source[89];
    memset(long_ascii_source, 'a', sizeof(long_ascii_source) - 1u);
    long_ascii_source[sizeof(long_ascii_source) - 1u] = '\0';
    display_size = mosaico_text_copy_line_ellipsis(
        voice_line, sizeof(voice_line), long_ascii_source);
    assert(display_size == sizeof(voice_line) - 1u);
    assert(memcmp(voice_line, long_ascii_source, 84u) == 0);
    assert((unsigned char)voice_line[84] == 0xe2u);
    assert((unsigned char)voice_line[85] == 0x80u);
    assert((unsigned char)voice_line[86] == 0xa6u);
    assert(voice_line[87] == '\0');

    char long_chinese_source[91];
    for (size_t index = 0; index < 30u; index++) {
        memcpy(long_chinese_source + index * 3u, "中", 3u);
    }
    long_chinese_source[sizeof(long_chinese_source) - 1u] = '\0';
    display_size = mosaico_text_copy_line_ellipsis(
        voice_line, sizeof(voice_line), long_chinese_source);
    assert(display_size == sizeof(voice_line) - 1u);
    assert(memcmp(voice_line, long_chinese_source, 84u) == 0);
    assert((unsigned char)voice_line[84] == 0xe2u);
    assert((unsigned char)voice_line[85] == 0x80u);
    assert((unsigned char)voice_line[86] == 0xa6u);
    assert(voice_line[87] == '\0');

    display_size = mosaico_text_copy_line_ellipsis(
        voice_line, sizeof(voice_line), "\tA\n\nB\r\t\x01\x80Z");
    assert(display_size == strlen("A B ?Z"));
    assert(strcmp(voice_line, "A B ?Z") == 0);

    /* Malformed sequences that only look well formed byte by byte become '?'
     * per byte, like every other malformed byte: an overlong NUL (it decodes
     * to U+0000 in LVGL), overlong 3- and 4-byte forms, a surrogate, a code
     * point above U+10FFFF and the never-valid F5 lead. */
    static const struct { const char *in, *out; } malformed[] = {
        {"A\xc0\x80" "B", "A??B"},
        {"A\xe0\x80\xafZ", "A???Z"},
        {"A\xf0\x80\x80\xafZ", "A????Z"},
        {"A\xed\xa0\x80Z", "A???Z"},
        {"A\xf4\x90\x80\x80Z", "A????Z"},
        {"A\xf5\x80\x80\x80Z", "A????Z"},
        {"\xe4\xb8" "", "??"},
    };
    for (size_t i = 0; i < sizeof malformed / sizeof malformed[0]; i++) {
        display_size = mosaico_text_copy_line_ellipsis(
            voice_line, sizeof(voice_line), malformed[i].in);
        assert(strcmp(voice_line, malformed[i].out) == 0);
        assert(display_size == strlen(malformed[i].out));
    }
    /* The boundaries of each range stay valid. */
    display_size = mosaico_text_copy_line_ellipsis(
        voice_line, sizeof(voice_line),
        "\xc2\x80\xe0\xa0\x80\xed\x9f\xbf\xf0\x90\x80\x80\xf4\x8f\xbf\xbf");
    assert(display_size == 16u);
    assert(memcmp(voice_line,
                  "\xc2\x80\xe0\xa0\x80\xed\x9f\xbf\xf0\x90\x80\x80\xf4\x8f\xbf\xbf",
                  16u) == 0);
    return 0;
}
