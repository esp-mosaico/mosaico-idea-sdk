# Canonical source list for the device-only voice component. Without XiaoZhi,
# the stubs of mosaico_voice_disabled.c stand in for the owner and its modules.
set(MOSAICO_VOICE_SOURCE_FILES
    "src/mosaico_voice_codec.c"
    "src/mosaico_voice_realtime_guard.c")

if(CONFIG_MOSAICO_XIAOZHI_ENABLE)
    list(APPEND MOSAICO_VOICE_SOURCE_FILES
        "src/mosaico_voice.c"
        "src/mosaico_voice_session.c"
        "src/mosaico_voice_realtime_session.c"
        "src/mosaico_voice_tts_flow.c"
        "src/mosaico_voice_protocol.c"
        "src/mosaico_voice_downlink.c"
        "src/mosaico_voice_provision.c"
        "src/mosaico_voice_pcm.c"
        "src/mosaico_voice_uplink.c"
        "src/mosaico_voice_tts.c"
        "src/mosaico_voice_turn.c"
        "src/mosaico_voice_realtime.c"
        "src/mosaico_voice_transport.c"
        "src/mosaico_voice_events.c"
        "src/mosaico_voice_response.c"
        "src/mosaico_voice_identity.c")
else()
    list(APPEND MOSAICO_VOICE_SOURCE_FILES "src/mosaico_voice_disabled.c")
endif()
