idf_component_register(
    SRCS "src/mosaico_task_reaper.c" "src/mosaico_task_delete_wrap.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_system freertos)

# ESP-IDF master currently lets esp_http_server delete its WithCaps task from
# that task's own external stack. Route every such self-delete through the
# process-lifetime static reaper while preserving external owner deletion.
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=vTaskDeleteWithCaps")
