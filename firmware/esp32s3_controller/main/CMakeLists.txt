set(COMMON_DIR "${CMAKE_CURRENT_LIST_DIR}/../../common")

idf_component_register(
    SRCS "main.cpp" "state_protocol.cpp" "profile_runtime.cpp" "apex_runtime.cpp"
         "gamepad_runtime.cpp" "gamepad_store.cpp"
         "ble_owner_store.cpp" "ble_transport.cpp"
         "${COMMON_DIR}/apex_parameters.c"
         "${COMMON_DIR}/hid_keyboard_state.c"
         "${COMMON_DIR}/hid_keyboard_led_protocol.c"
         "${COMMON_DIR}/hid_keyboard_led_mailbox.c"
         "${COMMON_DIR}/hid_keyboard_report_descriptor.c"
         "${COMMON_DIR}/hid_keyboard_bindings.c"
         "${COMMON_DIR}/hid_lifecycle_state.c"
         "${COMMON_DIR}/usb_startup_recovery_state.c"
         "${COMMON_DIR}/protocol_transaction_owner.c"
         "${COMMON_DIR}/ble_pairing_state.c"
         "${COMMON_DIR}/ble_owner_record.c"
         "${COMMON_DIR}/ble_stream_core.c"
         "${COMMON_DIR}/ble_lifecycle_state.c"
         "${COMMON_DIR}/ble_access_policy.c"
         "${COMMON_DIR}/ble_command_metrics.c"
         "${COMMON_DIR}/ble_notification_state.c"
         "${COMMON_DIR}/ble_start_diagnostics.c"
         "${COMMON_DIR}/pm_gamepad_state.c"
         "${COMMON_DIR}/pm_gamepad_link.c"
         "${COMMON_DIR}/pm_gamepad_mapping.c"
         "${COMMON_DIR}/apex_look_translator.c"
         "${COMMON_DIR}/gamepad_ui_passthrough.c"
    INCLUDE_DIRS "." "${COMMON_DIR}"
    PRIV_REQUIRES usb driver nvs_flash mbedtls littlefs esp_timer bt json
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE PM_RELEASE_BUILD=1)
