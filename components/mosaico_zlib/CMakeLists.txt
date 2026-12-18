# SPDX-License-Identifier: Apache-2.0
idf_component_register(
    SRCS "src/mosaico_zlib.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_rom log
)
