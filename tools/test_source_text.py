#!/usr/bin/env python3
"""The lookups the source-contract tests are built on (tools/source_text.py)."""

from __future__ import annotations

import unittest

import source_text
from source_text import (SourceLookupError, block_after, body_in, component_sources,
                         definition, definition_in)


SAMPLE = r"""
#include "x.h"
#define LIMIT 4u
static int s_count;  /* "{" in a comment */
static const char s_page[] = "{ not a block }";

typedef struct {
    int a;
} pair_t;

static void helper(void);

static void helper(void)
{
    const char *brace = "}";  // }
    char quote = '{';
#if CONFIG_FAST
    if (s_count) {
#else
    if (!s_count) {
#endif
        s_count++;
    }
}

#if CONFIG_FEATURE
int entry(int value) { return value + 1; }
#else
int entry(int value) { (void)value; return 0; }
#endif
"""


class SourceTextTests(unittest.TestCase):
    def test_braces_in_comments_literals_and_branches_do_not_count(self) -> None:
        helper = definition_in(SAMPLE, "helper")
        self.assertTrue(helper.startswith("static void helper(void)\n{"))
        self.assertTrue(helper.rstrip().endswith("s_count++;\n    }\n}"))
        self.assertIn("s_count++;", body_in(SAMPLE, "static void helper("))
        self.assertEqual("\n#endif\n        s_count++;\n    ",
                         block_after(SAMPLE, "if (!s_count)"))

    def test_macros_types_and_variables_are_definitions_too(self) -> None:
        self.assertEqual("#define LIMIT 4u", definition_in(SAMPLE, "LIMIT"))
        self.assertIn("int a;", definition_in(SAMPLE, "pair_t"))
        self.assertIn("not a block", definition_in(SAMPLE, "s_page"))

    def test_a_signature_prefix_must_match_the_head(self) -> None:
        self.assertIn("return value + 1;", definition_in(
            SAMPLE, "int entry(int value)", config={"CONFIG_FEATURE": True}))
        with self.assertRaisesRegex(SourceLookupError, "does not match"):
            definition_in(SAMPLE, "void helper(int", config={})

    def test_private_namespace_alias_keeps_source_function_lookup_unambiguous(self) -> None:
        alias = "#define helper mosaico_private_helper\n"
        source = alias + "int helper(void) { return 7; }\n"
        self.assertEqual("int helper(void) { return 7; }", definition_in(source, "helper"))
        self.assertEqual(alias.strip(), definition_in(alias, "helper"))
        with self.assertRaisesRegex(SourceLookupError, "2 definitions"):
            definition_in(source + "int helper(int x) { return x; }", "helper")

    def test_missing_and_repeated_definitions_fail_loudly(self) -> None:
        with self.assertRaisesRegex(SourceLookupError, "no definition of 'absent'"):
            definition_in(SAMPLE, "absent")
        with self.assertRaisesRegex(SourceLookupError, "2 definitions of 'entry'"):
            definition_in(SAMPLE, "entry", config={})
        self.assertIn("return 0;", definition_in(
            SAMPLE, "entry", config={"CONFIG_FEATURE": False}))

    def test_component_lookups_follow_the_source_lists(self) -> None:
        board = component_sources("mosaico_board")
        self.assertIn("components/mosaico_board/src/board_start.c", board)
        self.assertIn("components/mosaico_board/src/board_start_gsp.c", board)
        self.assertIn("components/mosaico_board/private/board_start.h", board)
        self.assertIn("board_backend_start_ui",
                      definition("mosaico_board_start_ex", "mosaico_board"))
        # A file two lists name is one definition, not two: mosaico_opa.c is in
        # mosaico_core's port list and its UI list.
        self.assertIn("alpha", definition("mosaico_opa_gsp_mix", "mosaico_core"))
        # The reference firmware's configuration picks the real voice entry
        # point over its XiaoZhi-disabled stub.
        self.assertNotIn("ESP_ERR_NOT_SUPPORTED",
                         definition("mosaico_voice_init", "mosaico_voice"))
        self.assertTrue(source_text.DEFAULT_CONFIG["CONFIG_MOSAICO_XIAOZHI_ENABLE"])


if __name__ == "__main__":
    unittest.main()
