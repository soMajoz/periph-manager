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
fn joystick_apex_can_layer_hid_mouse_jitter_without_replacing_physical_look() {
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
    assert!(header.contains("int16_t right_x"));
    assert!(header.contains("int16_t right_y"));
    assert!(!apex.contains("JITTER_GAMEPAD_UNIT"));
    assert!(gamepad.contains("gamepad_runtime_set_apex_layer"));
    assert!(gamepad.contains("pm_gamepad_mapping_apply"));
    assert!(gamepad.contains("output->right_x, output->right_y"));
    assert!(!gamepad.contains("output->mouse_x, output->mouse_y"));
    assert!(gamepad.contains("pm_gamepad_radial_compose"));
    assert!(main.contains("gamepad_runtime_set_apex_layer"));
    assert!(apex.contains("JITTER_GAMEPAD_HID_FRAME_US = 4000"));
    assert!(apex.contains("take_due_gamepad_hid_mouse_delta"));
    let hid_route = apex
        .split("if (joystick_hid_mouse_mode())")
        .nth(1)
        .and_then(|tail| tail.split("if (state.joystick_output)").next())
        .expect("Joystick HID jitter route should exist");
    assert!(hid_route.contains("take_due_gamepad_hid_mouse_delta"));
    assert!(apex.contains("state.hid_mouse_amplitude"));
    assert!(apex.contains("state.hid_mouse_dwell_frames"));
    assert!(apex.contains("state.hid_mouse_rate_scale_percent"));
    assert!(apex.contains("state.gamepad_hid_mouse_neutral_pending"));
    assert!(apex.contains("return take_due_jitter_delta(now_us"),
            "Mouse mode must retain its independent proven jitter scheduler");
    assert!(!apex.contains("queue_joystick_hid_mouse_neutral"));
    assert!(!apex.contains("hid_mouse_balance_"));
    assert!(!apex.contains("JITTER_STEAM_BASE_INTERVAL_MS"));
    assert!(!apex.contains("take_due_steam_mouse_delta"));

    let scheduled = main
        .split("ApexMouseOutput apex_output = {};")
        .nth(1)
        .and_then(|tail| tail.split("const uint32_t now = esp_log_timestamp();").next())
        .expect("Apex output routing block should exist");
    assert!(scheduled.contains("if (joystick_mode)"));
    assert!(scheduled.contains("apex_runtime_take_gamepad_output"));
    assert!(scheduled.contains("apex_runtime_take_scheduled_mouse_output"));
    assert!(scheduled.contains("send_apex_mouse_packet"));

    let apex_mouse_sender = main
        .split("static void send_apex_mouse_packet")
        .nth(1)
        .and_then(|tail| tail.split("static void gamepad_runtime_on_keyboard_report").next())
        .expect("dedicated Apex mouse sender should exist");
    assert!(apex_mouse_sender.contains("if (joystick_mode)"));
    assert!(apex_mouse_sender.contains("send_mouse_packet_unchecked"));
    assert!(apex_mouse_sender.contains("send_mouse_packet(event)"));
    assert!(main.matches("send_apex_mouse_packet").count() >= 3);

    let button_composer = main
        .split("static uint8_t compose_apex_mouse_buttons")
        .nth(1)
        .and_then(|tail| tail.split("static void send_apex_mouse_packet").next())
        .expect("Apex mouse button composition should be explicit");
    assert!(button_composer.contains("joystick_mode"));
    assert!(button_composer.contains("generated_buttons"));
    assert!(button_composer.contains("physical_buttons | generated_buttons"));
    assert!(scheduled.contains("compose_apex_mouse_buttons"));
    assert!(main.matches("release_downstream_hid_mouse_buttons").count() >= 2);
    assert!(main.contains("downstream_hid_mouse_neutral_requested.exchange"));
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
