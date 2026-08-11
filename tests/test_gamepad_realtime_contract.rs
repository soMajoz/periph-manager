#[test]
fn esp_routes_physical_state_through_fixed_runtime_and_dedicated_tx_task() {
    let main = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("ESP main source");
    let runtime = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/gamepad_runtime.cpp",
    )
    .expect("gamepad runtime source");
    let protocol = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    )
    .expect("state protocol source");
    let cmake = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/CMakeLists.txt",
    )
    .expect("ESP component CMake");

    assert!(main.contains("gamepad_runtime_on_keyboard"));
    assert!(main.contains("gamepad_runtime_on_mouse"));
    assert!(main.contains("gamepad_runtime_take_tx_frame"));
    assert!(main.contains("static void gamepad_tx_task"));
    assert!(main.contains("xTaskNotifyGive(gamepad_tx_task_handle)"));
    assert!(main.contains("gamepad_runtime_legacy_passthrough_enabled"));
    assert!(!main.contains("MOUSE_FLAG_JOYSTICK"));
    assert!(cmake.contains("gamepad_runtime.cpp"));
    assert!(cmake.contains("pm_gamepad_mapping.c"));
    assert!(cmake.contains("pm_gamepad_link.c"));

    for forbidden in [
        "nvs_",
        "fopen",
        "cJSON",
        "protocol_print",
        "ESP_LOG",
        "vTaskDelay",
        "malloc",
        "calloc",
        "realloc",
        "new ",
    ] {
        assert!(
            !runtime.contains(forbidden),
            "real-time gamepad runtime contains forbidden operation {forbidden}"
        );
    }

    let input_mode = protocol
        .split("if (strcmp(key, \"INPUT_MODE\") == 0)")
        .nth(1)
        .expect("input mode branch")
        .split("send_error(\"ARGUMENT\", \"unsupported SET key\")")
        .next()
        .expect("input mode branch end");
    assert!(input_mode.contains("input_mode_apply_callback"));
    assert!(!input_mode.contains("nvs_set_str"));
    assert!(!input_mode.contains("nvs_commit"));
    assert!(protocol.contains("pending_input_mode_valid"));
}

#[test]
fn physical_forwarding_and_safety_publication_precede_scripts_and_capture() {
    let main = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("ESP main source");
    let keyboard_block = main
        .split("while (xQueueReceive(keyboard_events")
        .nth(1)
        .expect("keyboard queue drain")
        .split("MouseEvent event")
        .next()
        .expect("keyboard queue drain end");
    let forward = keyboard_block
        .find("publish_pending_keyboard_state()")
        .expect("physical keyboard forward");
    let gamepad = keyboard_block
        .find("gamepad_runtime_on_keyboard")
        .expect("gamepad keyboard publication");
    let scripts = keyboard_block
        .find("process_physical_keyboard_runtime")
        .expect("keyboard scripts/capture");
    assert!(forward < gamepad && gamepad < scripts);

    for callback in ["gamepad_runtime_on_keyboard", "gamepad_runtime_on_mouse"] {
        let body = main
            .split(callback)
            .nth(1)
            .expect("runtime observation call");
        let sample = &body[..body.len().min(500)];
        for forbidden in ["nvs_", "fopen", "cJSON", "ESP_LOG", "protocol_print"] {
            assert!(!sample.contains(forbidden));
        }
    }
}
