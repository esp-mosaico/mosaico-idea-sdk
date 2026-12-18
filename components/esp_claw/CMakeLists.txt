idf_component_register(
    SRCS "src/esp_claw.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos nvs_flash esp_timer
    PRIV_REQUIRES esp_common log espressif__cjson
)
