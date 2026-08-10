#[test]
fn rejected_wifi_transport_cannot_consume_heap_before_usb_hid() {
    let main = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("controller main should be readable");
    let cmake = std::fs::read_to_string("firmware/esp32s3_controller/main/CMakeLists.txt")
        .expect("controller CMake should be readable");

    assert!(
        !main.contains("wifi_transport_start("),
        "Wi-Fi initialization exhausts USBH endpoint/control-pipe heap on the Corsair/Bloody hub"
    );
    assert!(!cmake.contains("wifi_transport.cpp"));
    assert!(!cmake.contains("esp_wifi"));
}

#[test]
fn host_status_response_has_room_for_ble_diagnostics_and_newline() {
    let protocol = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    )
    .expect("controller protocol should be readable");

    assert!(
        protocol.contains("char output[1280] = {}"),
        "the complete USBH/BLE status line is larger than the old 1024-byte buffer"
    );
    assert!(protocol.contains(" ble_cmd_p99_ms=%"));
    assert!(protocol.contains(" reset_reason=%"));
}

#[test]
fn ble_command_completion_cannot_pop_a_new_connection_command() {
    let transport = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/ble_transport.cpp",
    )
    .expect("BLE transport should be readable");

    assert!(transport.contains("uint32_t stream_generation;"));
    assert!(transport.contains("command.stream_generation = state.stream_generation;"));
    assert!(transport.contains("state.stream_generation == command.stream_generation"));
}
