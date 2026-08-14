#[test]
fn apex_runtime_has_no_random_or_rust_profile_dependency() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .unwrap_or_default();
    assert!(!source.contains("esp_random"));
    assert!(!source.contains("rand("));
    assert!(!source.contains("profile_runtime_"));
}

#[test]
fn apex_runtime_is_initialized_before_controller_storage_restore() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol source should be readable");
    let init = source
        .split("bool state_protocol_init()")
        .nth(1)
        .and_then(|tail| tail.split("void state_protocol_start").next())
        .expect("state protocol initialization should be present");
    let reset = init.find("apex_runtime_reset();").expect("Apex must be initialized");
    let restore = init.find("load_active_profile_firmware();").expect("storage must be restored");
    assert!(reset < restore, "Apex reset must precede controller-owned restore");

    let main = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("controller main source should be readable");
    let app_main = main.split("extern \"C\" void app_main(void)").nth(1)
        .expect("app_main should be present");
    assert!(!app_main.contains("apex_runtime_reset();"),
            "app_main must not wipe restored Apex state");
}

#[test]
fn apex_generated_layer_is_released_when_context_leaves_apex() {
    let main = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("controller main source should be readable");
    assert!(main.contains("if (apex_was_active && !apex_active)"));
    assert!(main.contains("release_generated_keyboard_state();"));
}

#[test]
fn capslock_physical_hid_edge_is_matched_inside_the_controller() {
    let bindings = std::fs::read_to_string("firmware/common/hid_keyboard_bindings.c")
        .expect("controller HID binding map should be readable");
    let bridge = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("controller bridge source should be readable");
    let runtime = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .expect("Apex runtime source should be readable");
    assert!(bindings.contains("case 0x39: return \"Caps Lock\""));
    assert!(bridge.contains("apex_runtime_on_physical_keyboard_binding(label, pressed,"));
    assert!(runtime.contains("char bindings[BINDING_COUNT][MAX_BIND_BYTES + 1]"));
    assert!(runtime.contains("copy_binding(static_cast<size_t>(field_id - 12), value)"));
    assert!(runtime.contains("apex_runtime_on_keyboard_binding(bind_id, pressed, now_us)"));
}

#[test]
fn joystick_mode_has_no_apex_jitter_generator_or_tuning_fields() {
    let header = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/apex_runtime.hpp",
    )
    .expect("Apex header should be readable");
    let apex = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/apex_runtime.cpp",
    )
    .expect("Apex runtime should be readable");
    let gamepad = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/gamepad_runtime.cpp",
    )
    .expect("gamepad runtime should be readable");
    let main = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/main.cpp",
    )
    .expect("controller main should be readable");

    assert!(header.contains("struct ApexGamepadOutput"));
    assert!(header.contains("uint32_t target_bits"));
    assert!(header.contains("apex_runtime_take_gamepad_output"));
    assert!(!header.contains("int16_t right_x"));
    assert!(!header.contains("int16_t right_y"));
    assert!(gamepad.contains("gamepad_runtime_set_apex_layer"));
    let apex_layer = gamepad
        .split("bool gamepad_runtime_set_apex_layer")
        .nth(1)
        .and_then(|tail| tail.split("bool gamepad_runtime_set_inventory_layer").next())
        .expect("Apex generated layer should exist");
    assert!(apex_layer.contains("pm_gamepad_mapping_apply"));
    assert!(!apex_layer.contains("output->right_x"));
    assert!(!apex_layer.contains("output->right_y"));
    assert!(main.contains("gamepad_runtime_set_apex_layer"));
    for removed in [
        "gamepad_jitter", "hid_mouse_", "JITTER_GAMEPAD",
        "take_due_gamepad", "joystick_hid_mouse",
    ] {
        assert!(!apex.contains(removed), "removed gamepad jitter token remains: {removed}");
    }
    let mouse_reports = apex
        .split("void apex_runtime_on_mouse_report")
        .nth(1)
        .and_then(|tail| tail.split("void apex_runtime_on_keyboard_binding").next())
        .expect("physical mouse route should exist");
    assert!(mouse_reports.contains("if (joystick_output || !jitter_gate_active())"));
    let scheduled_mouse = apex
        .split("bool apex_runtime_take_scheduled_mouse_output")
        .nth(1)
        .and_then(|tail| tail.split("bool apex_runtime_take_gamepad_output").next())
        .expect("scheduled mouse route should exist");
    assert!(scheduled_mouse.contains("if (state.joystick_output || !jitter_gate_active())"));
    assert!(apex.contains("return take_due_jitter_delta(now_us"),
            "Mouse mode must retain its independent proven jitter scheduler");

    let scheduled = main
        .split("ApexMouseOutput apex_output = {};")
        .nth(1)
        .and_then(|tail| tail.split("const uint32_t now = esp_log_timestamp();").next())
        .expect("Apex output routing block should exist");
    assert!(scheduled.contains("if (joystick_mode)"));
    assert!(scheduled.contains("apex_runtime_take_gamepad_output"));
    assert!(scheduled.contains("apex_runtime_take_scheduled_mouse_output"));
    assert!(scheduled.contains("send_apex_mouse_packet"));

    let button_composer = main
        .split("static uint8_t compose_apex_mouse_buttons")
        .nth(1)
        .and_then(|tail| tail.split("static void send_apex_mouse_packet").next())
        .expect("Apex mouse button composition should be explicit");
    assert!(button_composer.contains("joystick_mode"));
    assert!(button_composer.contains("generated_buttons"));
    assert!(button_composer.contains("physical_buttons | generated_buttons"));
    assert!(scheduled.contains("compose_apex_mouse_buttons"));
    let parameters = std::fs::read_to_string("firmware/common/apex_parameters.c")
        .expect("Apex parameter catalog should be readable");
    let desktop = std::fs::read_to_string("src/main.rs")
        .expect("desktop UI should be readable");
    let android = std::fs::read_to_string(
        "android/app/src/main/java/com/periphmanager/android/ui/DashboardView.kt",
    )
    .expect("Android UI should be readable");
    for field in 23..=30 {
        let token = format!("c1.f{field}");
        assert!(!desktop.contains(&token));
        assert!(!android.contains(&token));
    }
    assert!(!parameters.contains("apex_gamepad_jitter"));
    assert!(!parameters.contains("apex_hid_mouse"));
}

#[test]
fn usb_host_status_distinguishes_runtime_root_power_cycles_from_board_resets() {
    let main = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/main.cpp",
    )
    .expect("controller main should be readable");
    let protocol = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    )
    .expect("state protocol should be readable");

    assert!(main.contains("runtime_root_recovery_count"));
    assert!(main.contains("root_port_power_off_count"));
    assert!(main.contains("usb_host_lib_set_root_port_power(enable)"));
    assert!(protocol.contains("runtime_root_recovery=%"));
    assert!(protocol.contains("root_power_off=%"));
    assert!(protocol.contains("reset_reason=%"));
}
