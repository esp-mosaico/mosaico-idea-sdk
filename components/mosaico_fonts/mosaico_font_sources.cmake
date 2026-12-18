# Canonical source list of the fonts component. Every glyph the UI draws is
# built into the system scene from the glyph store (glyphs/, FONT-SOURCE.md);
# the conversation font's GSP catalog is mapped from the `font` partition at
# run time (decision O13).
set(MOSAICO_FONT_SOURCE_FILES
    "src/mosaico_gfb_reader.c"
    "src/mosaico_otf_cache.c"
    "src/mosaico_gsp_conversation_font.c"
)
