# SPDX-License-Identifier: Apache-2.0
idf_component_register(
    SRCS
        "src/mosaico_tz.c"
        "src/mosaico_tz_net.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_http_client mbedtls
)
