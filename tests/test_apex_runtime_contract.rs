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
    assert!(source.contains("void apex_runtime_tick()"));
    assert!(source.contains("PHASE_ARMOR"));
    assert!(header.contains("apex_runtime_tick"));
    let vectors = std::fs::read_to_string("firmware/esp32s3_controller/test/apex_runtime_vectors.json")
        .expect("Apex runtime vectors should be checked in");
    assert!(vectors.contains("caps_press_once"));
    assert!(vectors.contains("release_all"));
    assert!(vectors.contains("armor_requires_idle"));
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
    assert!(source.contains("if (!pressed && (bind_id == 1 || bind_id == 2)) clear_keyboard_report();"));
    assert!(!source.contains("state.jitter = !state.jitter"));
}

#[test]
fn capslock_raw_keyboard_edge_reaches_neutral_bind_three() {
    let dispatcher = std::fs::read_to_string("src/event_dispatcher.rs")
        .expect("desktop input dispatcher source should be readable");
    let dashboard = std::fs::read_to_string("src/main.rs")
        .expect("desktop dashboard source should be readable");
    assert!(dispatcher.contains("0x14 => Some(\"Caps Lock\".to_string())"));
    assert!(dispatcher.contains("Some(format!(\"K {bind_id} {state}\"))"));
    assert!(dashboard.contains("(self.apex_settings.caps_bind.clone(), 3)"));
}
