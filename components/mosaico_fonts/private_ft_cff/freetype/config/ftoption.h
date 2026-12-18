/* Trim unused internal tables without altering any public FreeType struct ABI. */
#include_next <freetype/config/ftoption.h>
#undef FT_CONFIG_OPTION_ADOBE_GLYPH_LIST
#undef FT_CONFIG_OPTION_MAC_FONTS
#undef FT_CONFIG_OPTION_GUESSING_EMBEDDED_RFORK
#undef FT_CONFIG_OPTION_INCREMENTAL
#undef TT_CONFIG_OPTION_BYTECODE_INTERPRETER
#undef CFF_CONFIG_OPTION_OLD_ENGINE
#undef T1_CONFIG_OPTION_OLD_ENGINE
