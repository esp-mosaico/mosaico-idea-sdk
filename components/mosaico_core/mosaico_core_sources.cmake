# Canonical source lists shared by ESP-IDF and the simulator (sim/gsp).
# Keep paths relative to the mosaico_core component root.

# The port's plain-C models (src/port/, their headers in private/):
# mosaico_opa, the opacity rules the GSP UI was matched against and the GSP
# opacity rail, which the UI builds (below), and mosaico_text_layout, the
# label layout, which no firmware builds. The host tests hold both to frozen
# vectors (sim/test_opa.c, test_text_layout.c, test_icon_fade.c).
set(MOSAICO_CORE_PORT_SOURCE_FILES
    "src/port/mosaico_opa.c"
    "src/port/mosaico_text_layout.c")

# The runtime's state units, its GSP entry point and its product until ABI
# v3. The simulator's runtime (sim/gsp) compiles them as the device does.
set(MOSAICO_CORE_RUNTIME_SOURCE_FILES
    "src/mosaico_countdown.c"
    "src/mosaico_reminders.c"
    "src/mosaico_runtime_scheduler.c"
    "src/mosaico_runtime.c"
    "src/mosaico_runtime_voice.c"
    "src/mosaico_runtime_product.c"
    "src/mosaico_runtime_chrome.c"
    "src/mosaico_runtime_setup.c"
    "optional/mosaico_onboarding_ui/mosaico_runtime_guide.c"
    "optional/mosaico_claw_web/mosaico_runtime_pairing.c"
    "src/mosaico_runtime_panel.c"
    "src/mosaico_runtime_content_motion.c"
    "src/mosaico_runtime_gesture.c"
    "src/mosaico_runtime_keys.c"
    "src/mosaico_runtime_init.c"
    "src/mosaico_content_adapter.c"
    "src/mosaico_product.c"
    "src/gsp/mosaico_gsp_runtime_entry.c"
    "src/gsp/mosaico_gsp_placeholder_product.c")
# The UI seam's implementation (private/mosaico_ui.h) on the precompiled
# system scene (components/mosaico_core/ui): the scene check both start-ups
# share, the seam's root (the build, the theme, the language and what GSP
# reports), every surface and the text filter, with mosaico_opa's GSP
# opacity rail.
set(MOSAICO_CORE_UI_SOURCE_FILES
    "src/gsp/mosaico_gsp_scene_check.c"
    "src/gsp/mosaico_ui_gsp_root.c"
    "src/gsp/mosaico_ui_gsp_chrome.c"
    "src/gsp/mosaico_ui_gsp_stage.c"
    "src/gsp/mosaico_ui_gsp_panel.c"
    "src/gsp/mosaico_ui_gsp_status.c"
    "src/gsp/mosaico_ui_gsp_voice.c"
    "src/gsp/mosaico_ui_gsp_text_filter.c"
    "src/port/mosaico_opa.c")
# Compile the selected presenters against the private GSP seam in the same
# target. Both host and device share the generated scene and include paths.
if(MOSAICO_WITH_WIFI_SETUP_UI)
    list(APPEND MOSAICO_CORE_RUNTIME_SOURCE_FILES "optional/mosaico_wifi_setup_ui/mosaico_runtime_wifi_setup.c")
    list(APPEND MOSAICO_CORE_UI_SOURCE_FILES "optional/mosaico_wifi_setup_ui/mosaico_ui_gsp_boot.c")
endif()
if(MOSAICO_WITH_XIAOZHI_SETUP_UI)
    list(APPEND MOSAICO_CORE_UI_SOURCE_FILES "optional/mosaico_xiaozhi_setup_ui/mosaico_ui_gsp_activation.c")
endif()
if(MOSAICO_WITH_ONBOARDING_UI)
    list(APPEND MOSAICO_CORE_UI_SOURCE_FILES "optional/mosaico_onboarding_ui/mosaico_ui_gsp_guide.c")
endif()
set(MOSAICO_CORE_PORTABLE_SOURCE_FILES
    ${MOSAICO_CORE_RUNTIME_SOURCE_FILES}
    ${MOSAICO_CORE_UI_SOURCE_FILES})
# The firmware adds the device start-up, what the board's services use (the
# persisted state's codec and the UI cues' sounds) and what products use (the
# manifest contract's check, mosaico_product_contract.h).
set(MOSAICO_CORE_SOURCE_FILES
    ${MOSAICO_CORE_PORTABLE_SOURCE_FILES}
    "src/gsp/mosaico_gsp_device_start.c"
    "src/mosaico_state_blob.c"
    "src/mosaico_product_contract.c"
    "src/ui/mosaico_ui_cues.c")
