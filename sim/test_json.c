/* SPDX-License-Identifier: Apache-2.0 */
#include "mosaico_json.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    char buf[64];
    assert(mosaico_json_escape(buf, sizeof(buf), "a\"b\\c\nd\re\tf\x01!") == 17u);
    assert(strcmp(buf, "a\\\"b\\\\c\\nd\\re\\tf!") == 0);
    assert(mosaico_json_escape(buf, 4u, "\"\"\"") == 2u);
    assert(strcmp(buf, "\\\"") == 0);
    assert(mosaico_json_escape(buf, sizeof(buf), NULL) == 0u && buf[0] == '\0');

    /* Consecutive backslash before closing quote must close string properly. */
    const char *doc = "{\"path\":\"C:\\\\\",\"title\":\"Hi \\\"Mosaico\\\"\\n2\",\"count\":-42,\"ok\":true,\"off\":false}";
    assert(mosaico_json_get_str(doc, "path", buf, sizeof(buf)));
    assert(strcmp(buf, "C:\\") == 0);
    assert(mosaico_json_get_str(doc, "title", buf, sizeof(buf)));
    assert(strcmp(buf, "Hi \"Mosaico\"\n2") == 0);

    int32_t count = 0;
    assert(mosaico_json_get_int(doc, "count", &count) && count == -42);
    bool ok = false, off = true;
    assert(mosaico_json_get_bool(doc, "ok", &ok) && ok);
    assert(mosaico_json_get_bool(doc, "off", &off) && !off);

    /* Missing key, malformed unclosed string, and truncation safety. */
    assert(!mosaico_json_get_str(doc, "missing", buf, sizeof(buf)));
    assert(!mosaico_json_get_str("{\"a\":\"unclosed", "a", buf, sizeof(buf)));
    assert(mosaico_json_get_str(doc, "title", buf, 5u));
    assert(strcmp(buf, "Hi \"") == 0);
    assert(!mosaico_json_get_int("{\"x\":\"123\"}", "x", &count));
    assert(!mosaico_json_get_int("{\"x\":trueish}", "x", &count));

    puts("[PASS] mosaico_json (escape, trailing backslash, str/int/bool, truncation)");
    return 0;
}
