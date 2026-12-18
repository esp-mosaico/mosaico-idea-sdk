# The gates and the reference sidecar are plain C shared with the host tests.
# With the wake word, mosaico_wake.c (AFE lifecycle, feed, fetch task, turns)
# and mosaico_wake_followup.c (the passive follow-up wait) build, plus
# mosaico_wake_barge.c for the experimental speech barge-in; without it, only
# the stubs of mosaico_wake_disabled.c.
set(srcs
    "src/mosaico_wake_barge_gate.c"
    "src/mosaico_wake_echo_correlation.c"
    "src/mosaico_wake_followup_gate.c"
    "src/mosaico_wake_reference_envelope.c"
    "src/mosaico_wake_reference_queue.c"
    "src/mosaico_wake_sr_alloc.c")
if(CONFIG_MOSAICO_WAKE_WORD_ENABLE)
    list(APPEND srcs "src/mosaico_wake.c" "src/mosaico_wake_followup.c")
    if(CONFIG_MOSAICO_WAKE_SPEECH_BARGE_ENABLE)
        list(APPEND srcs "src/mosaico_wake_barge.c")
    endif()
else()
    list(APPEND srcs "src/mosaico_wake_disabled.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "private"
    REQUIRES esp-sr
    PRIV_REQUIRES esp_timer esp_partition freertos heap mosaico_task)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/mosaico_wake_model.cmake")
mosaico_add_wake_model_contract(${COMPONENT_LIB})

# ESP-SR asks for its 51 KB input ring without a memory type; the wrapper sends
# such large requests to PSRAM first (src/mosaico_wake_sr_alloc.c).
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=heap_caps_aligned_alloc" "-Wl,-u,__wrap_heap_caps_aligned_alloc")
