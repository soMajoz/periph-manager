cmake_minimum_required(VERSION 3.16)

project(hid_keyboard_state_tests C CXX)

enable_testing()

add_executable(test_hid_keyboard_state
    hid_keyboard_state.c
    tests/test_hid_keyboard_state.c
)

target_include_directories(test_hid_keyboard_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_keyboard_state PRIVATE c_std_11 cxx_std_11)
if(MSVC)
    target_compile_options(test_hid_keyboard_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_keyboard_state PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_keyboard_state COMMAND test_hid_keyboard_state)

add_executable(test_hid_keyboard_state_cpp
    hid_keyboard_state.c
    tests/test_hid_keyboard_state_cpp.cpp
)

target_include_directories(test_hid_keyboard_state_cpp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_keyboard_state_cpp PRIVATE c_std_11 cxx_std_11)
if(MSVC)
    target_compile_options(test_hid_keyboard_state_cpp PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_keyboard_state_cpp PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_keyboard_state_cpp COMMAND test_hid_keyboard_state_cpp)

add_executable(test_hid_lifecycle_state
    hid_lifecycle_state.c
    tests/test_hid_lifecycle_state.c
)

target_include_directories(test_hid_lifecycle_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_lifecycle_state PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_hid_lifecycle_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_lifecycle_state PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_lifecycle_state COMMAND test_hid_lifecycle_state)

add_executable(test_usb_startup_recovery_state
    usb_startup_recovery_state.c
    tests/test_usb_startup_recovery_state.c
)

target_include_directories(test_usb_startup_recovery_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_usb_startup_recovery_state PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_usb_startup_recovery_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_usb_startup_recovery_state PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME usb_startup_recovery_state COMMAND test_usb_startup_recovery_state)

add_executable(test_hid_keyboard_led_protocol
    hid_keyboard_led_protocol.c
    tests/test_hid_keyboard_led_protocol.c
)

target_include_directories(test_hid_keyboard_led_protocol PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_keyboard_led_protocol PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_hid_keyboard_led_protocol PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_keyboard_led_protocol PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_keyboard_led_protocol COMMAND test_hid_keyboard_led_protocol)

add_executable(test_hid_keyboard_led_mailbox
    hid_keyboard_led_mailbox.c
    tests/test_hid_keyboard_led_mailbox.c
)

target_include_directories(test_hid_keyboard_led_mailbox PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_keyboard_led_mailbox PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_hid_keyboard_led_mailbox PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_keyboard_led_mailbox PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_keyboard_led_mailbox COMMAND test_hid_keyboard_led_mailbox)

add_executable(test_hid_keyboard_report_descriptor
    hid_keyboard_report_descriptor.c
    tests/test_hid_keyboard_report_descriptor.c
)

target_include_directories(test_hid_keyboard_report_descriptor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_keyboard_report_descriptor PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_hid_keyboard_report_descriptor PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_keyboard_report_descriptor PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_keyboard_report_descriptor COMMAND test_hid_keyboard_report_descriptor)

add_executable(test_hid_keyboard_bindings
    hid_keyboard_bindings.c
    tests/test_hid_keyboard_bindings.c
)

target_include_directories(test_hid_keyboard_bindings PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_hid_keyboard_bindings PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_hid_keyboard_bindings PRIVATE /W4 /WX)
else()
    target_compile_options(test_hid_keyboard_bindings PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME hid_keyboard_bindings COMMAND test_hid_keyboard_bindings)

add_executable(test_apex_runtime
    apex_parameters.c
    ../esp32s3_controller/main/apex_runtime.cpp
    tests/test_apex_runtime.cpp
)

target_include_directories(test_apex_runtime PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp32s3_controller/main
)
target_compile_features(test_apex_runtime PRIVATE cxx_std_11)
if(MSVC)
    target_compile_definitions(test_apex_runtime PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(test_apex_runtime PRIVATE /W4 /WX)
else()
    target_compile_options(test_apex_runtime PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME apex_runtime COMMAND test_apex_runtime)

add_executable(test_apex_parameters
    apex_parameters.c
    tests/test_apex_parameters.c
)

target_include_directories(test_apex_parameters PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_apex_parameters PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_apex_parameters PRIVATE /W4 /WX)
else()
    target_compile_options(test_apex_parameters PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME apex_parameters COMMAND test_apex_parameters)

add_executable(test_ble_pairing_state
    ble_pairing_state.c
    tests/test_ble_pairing_state.c
)

target_include_directories(test_ble_pairing_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_pairing_state PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_pairing_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_pairing_state PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_pairing_state COMMAND test_ble_pairing_state)

add_executable(test_ble_owner_record
    ble_owner_record.c
    tests/test_ble_owner_record.c
)

target_include_directories(test_ble_owner_record PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_owner_record PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_owner_record PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_owner_record PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_owner_record COMMAND test_ble_owner_record)

add_executable(test_ble_stream_core
    ble_stream_core.c
    tests/test_ble_stream_core.c
)

target_include_directories(test_ble_stream_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_stream_core PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_stream_core PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_stream_core PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_stream_core COMMAND test_ble_stream_core)

add_executable(test_protocol_transaction_owner
    protocol_transaction_owner.c
    tests/test_protocol_transaction_owner.c
)

target_include_directories(test_protocol_transaction_owner PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_protocol_transaction_owner PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_protocol_transaction_owner PRIVATE /W4 /WX)
else()
    target_compile_options(test_protocol_transaction_owner PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME protocol_transaction_owner COMMAND test_protocol_transaction_owner)

add_executable(test_ble_lifecycle_state
    ble_lifecycle_state.c
    tests/test_ble_lifecycle_state.c
)

target_include_directories(test_ble_lifecycle_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_lifecycle_state PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_lifecycle_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_lifecycle_state PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_lifecycle_state COMMAND test_ble_lifecycle_state)

add_executable(test_ble_access_policy
    ble_access_policy.c
    ble_owner_record.c
    tests/test_ble_access_policy.c
)

target_include_directories(test_ble_access_policy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_access_policy PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_access_policy PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_access_policy PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_access_policy COMMAND test_ble_access_policy)

add_executable(test_ble_command_metrics
    ble_command_metrics.c
    tests/test_ble_command_metrics.c
)

target_include_directories(test_ble_command_metrics PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_command_metrics PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_command_metrics PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_command_metrics PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_command_metrics COMMAND test_ble_command_metrics)

add_executable(test_ble_start_diagnostics
    ble_start_diagnostics.c
    tests/test_ble_start_diagnostics.c
)

target_include_directories(test_ble_start_diagnostics PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_start_diagnostics PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_start_diagnostics PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_start_diagnostics PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME ble_start_diagnostics COMMAND test_ble_start_diagnostics)

add_executable(test_ble_notification_state
    tests/test_ble_notification_state.c
    ble_notification_state.c
)
target_include_directories(test_ble_notification_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_ble_notification_state PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_ble_notification_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_ble_notification_state PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME ble_notification_state COMMAND test_ble_notification_state)

add_executable(test_pm_gamepad_state
    pm_gamepad_state.c
    tests/test_pm_gamepad_state.c
)
target_include_directories(test_pm_gamepad_state PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_pm_gamepad_state PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_pm_gamepad_state PRIVATE /W4 /WX)
else()
    target_compile_options(test_pm_gamepad_state PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME pm_gamepad_state COMMAND test_pm_gamepad_state)

add_executable(test_pm_gamepad_link
    pm_gamepad_state.c
    pm_gamepad_link.c
    tests/test_pm_gamepad_link.c
)
target_include_directories(test_pm_gamepad_link PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_pm_gamepad_link PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_pm_gamepad_link PRIVATE /W4 /WX)
else()
    target_compile_options(test_pm_gamepad_link PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME pm_gamepad_link COMMAND test_pm_gamepad_link)

add_executable(test_xinput_output
    pm_gamepad_state.c
    pm_gamepad_link.c
    ../rp2040_mouse_bridge/src/xinput_output.c
    tests/test_xinput_output.c
)
target_include_directories(test_xinput_output PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../rp2040_mouse_bridge/src
)
target_compile_features(test_xinput_output PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_xinput_output PRIVATE /W4 /WX)
else()
    target_compile_options(test_xinput_output PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME xinput_output COMMAND test_xinput_output)

add_executable(test_pm_gamepad_mapping
    pm_gamepad_state.c
    pm_gamepad_mapping.c
    tests/test_pm_gamepad_mapping.c
)
target_include_directories(test_pm_gamepad_mapping PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_pm_gamepad_mapping PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_pm_gamepad_mapping PRIVATE /W4 /WX)
else()
    target_compile_options(test_pm_gamepad_mapping PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME pm_gamepad_mapping COMMAND test_pm_gamepad_mapping)

add_executable(test_apex_look_translator
    apex_look_translator.c
    tests/test_apex_look_translator.c
)
target_include_directories(test_apex_look_translator PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_apex_look_translator PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_apex_look_translator PRIVATE /W4 /WX)
else()
    target_compile_options(test_apex_look_translator PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME apex_look_translator COMMAND test_apex_look_translator)

add_executable(test_gamepad_ui_passthrough
    gamepad_ui_passthrough.c
    tests/test_gamepad_ui_passthrough.c
)
target_include_directories(test_gamepad_ui_passthrough PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_gamepad_ui_passthrough PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_gamepad_ui_passthrough PRIVATE /W4 /WX)
else()
    target_compile_options(test_gamepad_ui_passthrough PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME gamepad_ui_passthrough COMMAND test_gamepad_ui_passthrough)

add_library(test_gamepad_runtime_common STATIC
    apex_look_translator.c
    pm_gamepad_state.c
    pm_gamepad_link.c
    pm_gamepad_mapping.c
)
target_include_directories(test_gamepad_runtime_common PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(test_gamepad_runtime_common PRIVATE c_std_11)
if(MSVC)
    target_compile_options(test_gamepad_runtime_common PRIVATE /W4 /WX)
else()
    target_compile_options(test_gamepad_runtime_common PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(test_gamepad_runtime
    ../esp32s3_controller/main/gamepad_runtime.cpp
    tests/test_gamepad_runtime.cpp
)
target_include_directories(test_gamepad_runtime PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp32s3_controller/main
)
target_compile_features(test_gamepad_runtime PRIVATE cxx_std_11)
target_link_libraries(test_gamepad_runtime PRIVATE test_gamepad_runtime_common)
if(MSVC)
    target_compile_options(test_gamepad_runtime PRIVATE /W4 /WX)
else()
    target_compile_options(test_gamepad_runtime PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME gamepad_runtime COMMAND test_gamepad_runtime)

add_executable(test_gamepad_presence_toggle
    ../esp32s3_controller/main/gamepad_runtime.cpp
    tests/test_gamepad_presence_toggle.cpp
)
target_include_directories(test_gamepad_presence_toggle PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp32s3_controller/main
)
target_compile_features(test_gamepad_presence_toggle PRIVATE cxx_std_11)
target_link_libraries(test_gamepad_presence_toggle PRIVATE test_gamepad_runtime_common)
if(MSVC)
    target_compile_options(test_gamepad_presence_toggle PRIVATE /W4 /WX)
else()
    target_compile_options(test_gamepad_presence_toggle PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME gamepad_presence_toggle COMMAND test_gamepad_presence_toggle)

add_executable(test_gamepad_store
    pm_gamepad_state.c
    pm_gamepad_mapping.c
    ../esp32s3_controller/main/gamepad_store.cpp
    tests/test_gamepad_store.cpp
)
target_include_directories(test_gamepad_store PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp32s3_controller/main
)
target_compile_features(test_gamepad_store PRIVATE cxx_std_11)
if(MSVC)
    target_compile_definitions(test_gamepad_store PRIVATE _Static_assert=static_assert)
    target_compile_options(test_gamepad_store PRIVATE /W4 /WX)
else()
    target_compile_options(test_gamepad_store PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME gamepad_store COMMAND test_gamepad_store)

add_executable(test_xinput_integration
    apex_look_translator.c
    pm_gamepad_state.c
    pm_gamepad_link.c
    pm_gamepad_mapping.c
    ../esp32s3_controller/main/gamepad_runtime.cpp
    ../rp2040_mouse_bridge/src/xinput_output.c
    tests/test_xinput_integration.cpp
)
target_include_directories(test_xinput_integration PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../esp32s3_controller/main
    ${CMAKE_CURRENT_SOURCE_DIR}/../rp2040_mouse_bridge/src
)
target_compile_features(test_xinput_integration PRIVATE c_std_11 cxx_std_11)
if(MSVC)
    target_compile_options(test_xinput_integration PRIVATE /W4 /WX)
else()
    target_compile_options(test_xinput_integration PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME xinput_integration COMMAND test_xinput_integration)
