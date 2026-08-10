#[test]
fn apex_runtime_has_no_random_or_rust_profile_dependency() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .unwrap_or_default();
    assert!(!source.contains("esp_random"));
    assert!(!source.contains("rand("));
    assert!(!source.contains("profile_runtime_"));
}

#[test]
fn apex_actions_are_edge_driven() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .expect("Apex runtime source should be readable");
    let header = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.hpp")
        .expect("Apex runtime header should be readable");
    assert!(source.contains("void apex_runtime_tick(int64_t now_us)"));
    assert!(source.contains("GENERATED_KEY_DWELL_US = 6000"));
    assert!(source.contains("PHASE_ARMOR"));
    assert!(header.contains("apex_runtime_tick"));
    let vectors = std::fs::read_to_string("firmware/esp32s3_controller/test/apex_runtime_vectors.json")
        .expect("Apex runtime vectors should be checked in");
    assert!(vectors.contains("caps_press_once"));
    assert!(vectors.contains("release_all"));
    assert!(vectors.contains("armor_requires_idle"));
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
fn apex_jitter_separates_master_enable_from_capslock_runtime_toggle() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .expect("Apex runtime source should be readable");
    assert!(source.contains("bool jitter_enabled = false"));
    assert!(source.contains("bool jitter_active = false"));
    assert!(source.contains("state.jitter_enabled && state.jitter_active && state.lmb && state.rmb"));
    assert!(source.contains("state.jitter_enabled = parse_bool_value"));
    assert!(source.contains("state.jitter_active = state.jitter_enabled"));
    assert!(source.contains("if (pressed && state.jitter_enabled)"));
    assert!(source.contains("if (!pressed && (bind_id == 1 || bind_id == 2)) {"));
    assert!(source.contains("begin_phase(PHASE_IDLE);"));
    assert!(!source.contains("state.jitter = !state.jitter"));
}

#[test]
fn apex_mouse_motion_does_not_publish_runtime_events_at_hid_report_rate() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .expect("Apex runtime source should be readable");
    let mouse_handler = source
        .split("void apex_runtime_on_mouse_report")
        .nth(1)
        .and_then(|tail| tail.split("void apex_runtime_on_keyboard_binding").next())
        .expect("Apex mouse handler should be present");

    assert!(mouse_handler.contains("state.lmb != previous_lmb || state.rmb != previous_rmb"));
    assert!(!mouse_handler.trim_end().ends_with("mark_changed();\n}"));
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
    assert!(bridge.contains("apex_runtime_on_physical_keyboard_binding(label, pressed)"));
    assert!(runtime.contains("char bindings[BINDING_COUNT][MAX_BIND_BYTES + 1]"));
    assert!(runtime.contains("copy_binding(static_cast<size_t>(field_id - 12), value)"));
    assert!(runtime.contains("apex_runtime_on_keyboard_binding(bind_id, pressed)"));
}
